# MusicHA firmware v2.5.1
Version string: `2.5.1` (`FIRMWARE_VERSION`). Target chip: ESP32-P4, 16 MB flash, partition table `default_16MB.csv`
(application slots of 0x640000 bytes).
Checksums: see `SHA256SUMS.txt` (`shasum -a 256 -c SHA256SUMS.txt`).
## Files
| File | Role | Size (bytes) | Board |
|---|---|---|---|
| `firmware-4inch.bin` | OTA image (application only) | 2777664 | 4" board, chip revision below v3 (v0.x, v1.0, v1.3) |
| `firmware-4inch-r3.bin` | OTA image (application only) | 2779344 | 4" board, chip revision v3.x |
| `firmware-7inch.bin` | OTA image (application only) | 2831616 | 7" board, chip revision below v3 |
| `factory-esp32_4inch-v2.5.1.bin` | Factory image (bootloader, partition table, otadata, application) | 2843200 | 4" board, chip revision below v3 |
| `factory-esp32_4inch_r3-v2.5.1.bin` | Factory image | 2844880 | 4" board, chip revision v3.x |
| `factory-esp32_7inch-v2.5.1.bin` | Factory image | 2897152 | 7" board, chip revision below v3 |
Factory images are written at offset `0x0` over USB-C and replace everything in flash except NVS (unless you erase first).
OTA images keep settings. No `.elf` or `.map` files are shipped.
Build memory use (linker report): 4": RAM 33872 B, flash 2681774 B; 4" r3: RAM 158796 B, flash 2683940 B; 7": RAM 36344 B, flash 2736306 B.
## Chip revision v1.3
There is no separate v1.3 file. A v1.3 chip belongs to the pre-rev3 family (v0.x to v1.99), so it uses
`firmware-4inch.bin` (4" board) or `firmware-7inch.bin` (7" board), and the matching `factory-esp32_4inch-v2.5.1.bin` or
`factory-esp32_7inch-v2.5.1.bin`. The build environment `esp32_4inch_v13` is a named build target for that hardware. It uses
the same libraries, board definition, 360 MHz CPU clock and flash/PSRAM settings as `esp32_4inch`, plus the define
`SONOS_SILICON_V13=1`. Its output is published under the `firmware-4inch.bin` name. The `firmware-4inch.bin` in this
release comes from `esp32_4inch`; the `esp32_4inch_v13` build (2777920 bytes) is not shipped as a separate file.
Never flash `firmware-4inch-r3.bin` to a v1.3 chip.
## What is in this release
- The favorite that is playing is highlighted in the favorites on the Amber player.
- After you pick a favorite, the panel waits up to 20 s for it to play and otherwise returns to what played before. It does not revert while the Sonos cannot be reached.
- The play/pause button shows the state the Sonos reports (including changes made from another app); polling is faster for this.
- The play/pause button is greyed out when the panel has no communication with the Sonos.
- Everything else is as in 2.5.0. Auto-update checks the `NickBNY/MusicHA-ESP32` releases (Stable channel only, installs only when idle).
- Update path: panels on 2.5.0 are offered 2.5.1 automatically, or via Settings > Firmware Update > Check for Updates.
- Reproducibility: the images were built with `-ffile-prefix-map`, `-fdebug-prefix-map` and `-fmacro-prefix-map` mapping the build directory to `/home/builder`, so no local paths are embedded.
## Warnings
- A chip at revision v3.x must never receive the pre-rev3 image, and a pre-rev3 chip must never receive the r3 image. The image header does not enforce this. Check the revision first (see FLASHING.md).
- The board has two USB-C ports and only one talks to a computer.
- Nothing in this release was run on hardware. The images are built only; the host tests (534 cases) passed.
- ESPHome / Home Assistant integration, Debug and UPnP event subscriptions are off by default. ESPHome and Debug are enabled in Settings; UPnP event subscriptions have no Settings switch and need a build with `-DSONOS_EVENTS_DEFAULT_ON=1`.
- The LVGL -O2 build option is off in these images.
