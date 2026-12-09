# Flashing MusicHA v2.6.0
All file names are relative to the directory containing this file. Replace `<PORT>` with your serial port
(for example `/dev/ttyACM0`, `/dev/cu.usbmodem...` or `COM5`). Requires `esptool` 4.8 or newer.
## 1. Verify the files
    shasum -a 256 -c SHA256SUMS.txt
## 2. Read the board revision
    esptool --chip esp32p4 --port <PORT> chip-id
The output contains a line such as `ESP32-P4 (revision v1.0)`, `(revision v1.3)` or `(revision v3.2)`.
- Revision below v3 (v0.x, v1.0, v1.3): use the `esp32_4inch` or `esp32_7inch` files.
- Revision v3.x: use the `esp32_4inch_r3` files (4" board only).
Do not cross these. A chip at revision v3.x must never receive the pre-rev3 image, and a pre-rev3 chip must never
receive the r3 image. The image header does not stop a wrong flash. A mismatched image will not run correctly; this
release adds a boot check that shows "Wrong firmware for this chip", but do not rely on it.
### Chip revision v1.3
A v1.3 chip uses the pre-rev3 files: `firmware-4inch.bin` and `factory-esp32_4inch-v2.6.0.bin` on the 4" board,
`firmware-7inch.bin` and `factory-esp32_7inch-v2.6.0.bin` on the 7" board. There is no separate v1.3 file. The build
environment `esp32_4inch_v13` is the named build target for v1.3 hardware; it matches `esp32_4inch` (same libraries, 360 MHz
CPU) and is published under the name `firmware-4inch.bin`. Do not use the `_r3` files on v1.3.
## 3. Flash the factory image over USB-C
The board has two USB-C ports. Only one is wired to the chip's serial/USB interface. If `<PORT>` does not appear,
move the cable to the other port.
Example for the 4" pre-rev3 board (including v1.3):
    esptool --chip esp32p4 --port <PORT> --baud 460800 write_flash 0x0 factory-esp32_4inch-v2.6.0.bin
Use `factory-esp32_4inch_r3-v2.6.0.bin` or `factory-esp32_7inch-v2.6.0.bin` for the other boards.
If the board does not enter download mode, hold BOOT while pressing RESET, then retry.
The factory image holds the bootloader (`0x2000`), partition table (`0x8000`), otadata (`0xe000`) and the
application (`0x10000`). Writing at `0x0` does not erase the NVS partition unless you run `erase_flash` first.
On first boot the device restores its speakers from NVS. After `erase_flash` it scans for speakers instead.
## 4. Apply an OTA image (keeps settings)
Use the matching `firmware-*.bin`. Either:
- Serve it from a release of the repository that `GITHUB_REPO` points at (default `NickBNY/MusicHA-ESP32`) and let
  auto-update fetch it. The release needs a higher version than the one on the device and an asset named
  `firmware-4inch.bin`, `firmware-4inch-r3.bin` or `firmware-7inch.bin`. Auto-install follows the Stable channel only
  and runs only when the panel is idle (5 minutes without touch); or
- Write it to the first application slot over USB-C (offset `0x10000`):
      esptool --chip esp32p4 --port <PORT> write_flash 0x10000 firmware-4inch.bin
  The 16 MB partition table has two 0x640000-byte slots, `ota_0` at `0x10000` and `ota_1` at `0x650000`.
  If the device was running from `ota_1`, the bootloader keeps booting that slot; use the factory image instead in that case.
## 5. Before you rely on it
- Nothing in this release was run on hardware. The images are built only; the host tests (747 cases) passed. Home Assistant control has not been tried against a real Home Assistant. Please report what you see.
- Home Assistant control is off by default. To use it, turn on Enable and Allow Home Assistant control in Settings > General > Home Assistant, then copy the encryption key to Home Assistant. Debug and UPnP event subscriptions are also off by default; UPnP event subscriptions have no Settings switch.
- The panel looks up its time zone and units from its public IP address (ip-api.com, plain HTTP) by default. Switch it off at Settings > Clock > Location & units.
- Wi-Fi power save is never enabled, and the saved Wi-Fi password survives updates. Settings > WiFi > Reconnect rejoins in one tap.
- With saved Wi-Fi credentials, 180 s without Wi-Fi shows a 10 s countdown and restarts the panel (at most twice in 6 hours).
## 6. Go back
Flash the factory image of the earlier release you want (step 3). This replaces the bootloader, partition table and application.
To keep settings, write only that release's `firmware-*.bin` at `0x10000` as in step 4.
