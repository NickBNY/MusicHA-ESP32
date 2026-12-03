# MusicHA firmware v2.4.1
Version string: `2.4.1` (`FIRMWARE_VERSION`). Target chip: ESP32-P4, 16 MB flash, partition table `default_16MB.csv`
(application slots of 0x640000 bytes).
Source: commit `c26f2a63855c5ac62e61cf5f58b9d9c87c7cfd4b` (branch `feature/musicha-v2.4.1-final`), built with a clean tree.
Checksums: see `SHA256SUMS.txt` (`shasum -a 256 -c SHA256SUMS.txt`).
## Files
| File | Role | Size (bytes) | Board |
|---|---|---|---|
| `firmware-4inch.bin` | OTA image (application only) | 2676192 | 4" board, chip revision below v3 |
| `firmware-4inch-r3.bin` | OTA image (application only) | 2677760 | 4" board, chip revision v3.x |
| `firmware-7inch.bin` | OTA image (application only) | 2730288 | 7" board, chip revision below v3 |
| `factory-esp32_4inch-v2.4.1.bin` | Factory image (bootloader, partition table, otadata, application) | 2741728 | 4" board, chip revision below v3 |
| `factory-esp32_4inch_r3-v2.4.1.bin` | Factory image | 2743296 | 4" board, chip revision v3.x |
| `factory-esp32_7inch-v2.4.1.bin` | Factory image | 2795824 | 7" board, chip revision below v3 |
Factory images are written at offset `0x0` over USB-C and replace everything in flash except NVS (unless you erase first).
OTA images keep settings. No `.elf` or `.map` files are shipped.
Build memory use (linker report): 4": RAM 33460 B, flash 2596304 B; 4" r3: RAM 147652 B, flash 2597582 B; 7": RAM 35872 B, flash 2650198 B.
## What is in this release
- Connectivity supervisor. It watches Wi-Fi, the router, the speaker, the polling and art tasks and the network lock,
  and repairs in order of least disruption: clear latches, Wi-Fi reconnect, Wi-Fi cycle, resolve speakers again,
  restart the Sonos tasks, and as the last step reboot. It reboots at most 2 times inside any 6-hour window and never
  from a run younger than 10 minutes (reboot-loop guard).
- Status line on the Settings > General device card:
  - `Network: OK`: nothing wrong detected.
  - `Network: Wi-Fi reconnecting`: Wi-Fi is down or the router does not answer; a repair is in progress.
  - `Network: Speaker not answering`: the speaker, the polling task or the network lock is stuck.
  - `Network: Restarted by supervisor`: the last run ended with a supervisor restart; clears after about 5 minutes of healthy uptime.
  - `Network: Restart limit reached`: a fault persists and the 2-restarts-per-6-hours limit is used up, so the supervisor makes no further restart in that window.
- Player tiles: recently played albums, favorites and stations fill the right side of the player with duplicates
  removed. Pressing a play button or a tile shows visual feedback that stays until Sonos confirms the action.
- UI lint: labels that use LONG_DOT now have a bounded height so long text ends in an ellipsis instead of wrapping, and one-off colours are named. `python3 tools/ui_lint.py --strict` reports 0 findings.
- Speakers and groups are remembered; on first boot the device restores speakers from NVS.
- Auto-update checks the `NickBNY/MusicHA-ESP32` releases (Stable channel only, installs only when idle, each version once).
## Warnings
- A chip at revision v3.x must never receive the pre-rev3 image, and a pre-rev3 chip must never receive the r3 image. The image header does not enforce this. Check the revision first (see FLASHING.md).
- The board has two USB-C ports and only one talks to a computer.
- Nothing in this release was run on hardware. The images are built only; the host tests (269 cases) passed.
- ESPHome / Home Assistant integration and Debug are off by default. Enable them in Settings.
- Camera support is not included.
