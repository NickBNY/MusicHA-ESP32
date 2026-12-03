# Flashing MusicHA v2.4.1
All file names are relative to the directory containing this file. Replace `<PORT>` with your serial port
(for example `/dev/ttyACM0`, `/dev/cu.usbmodem...` or `COM5`). Requires `esptool` 4.8 or newer.
## 1. Verify the files
    shasum -a 256 -c SHA256SUMS.txt
## 2. Read the board revision
    esptool --chip esp32p4 --port <PORT> chip-id
The output contains a line such as `ESP32-P4 (revision v1.0)` or `(revision v3.2)`.
- Revision below v3 (v0.x, v1.x): use the `esp32_4inch` or `esp32_7inch` files.
- Revision v3.x: use the `esp32_4inch_r3` files (4" board only).
Do not cross these. A chip at revision v3.x must never receive the pre-rev3 image, and a pre-rev3 chip must never
receive the r3 image. The image header does not stop a wrong flash, and a mismatched image will not boot.
## 3. Flash the factory image over USB-C
The board has two USB-C ports. Only one is wired to the chip's serial/USB interface. If `<PORT>` does not appear,
move the cable to the other port.
Example for the 4" pre-rev3 board:
    esptool --chip esp32p4 --port <PORT> --baud 460800 write_flash 0x0 factory-esp32_4inch-v2.4.1.bin
Use `factory-esp32_4inch_r3-v2.4.1.bin` or `factory-esp32_7inch-v2.4.1.bin` for the other boards.
If the board does not enter download mode, hold BOOT while pressing RESET, then retry.
The factory image holds the bootloader (`0x2000`), partition table (`0x8000`), otadata (`0xe000`) and the
application (`0x10000`). Writing at `0x0` does not erase the NVS partition unless you run `erase_flash` first.
On first boot the device restores its speakers from NVS. After `erase_flash` it scans for speakers instead.
## 4. Apply an OTA image (keeps settings)
Use the matching `firmware-*.bin`. Either:
- Serve it from a release of the repository that `GITHUB_REPO` points at (default `NickBNY/MusicHA-ESP32`) and let
  auto-update fetch it. The release needs a higher version than the one on the device and an asset named
  `firmware-4inch.bin`, `firmware-4inch-r3.bin` or `firmware-7inch.bin`. Auto-install runs only on the Stable
  channel and only after 5 minutes without touch; or
- Write it to the first application slot over USB-C (offset `0x10000`):
      esptool --chip esp32p4 --port <PORT> write_flash 0x10000 firmware-4inch.bin
  The 16 MB partition table has two 0x640000-byte slots, `ota_0` at `0x10000` and `ota_1` at `0x650000`.
  If the device was running from `ota_1`, the bootloader keeps booting that slot; use the factory image instead in that case.
## 5. After the first boot
Open Settings > General. The Device card shows a network status line from the connectivity supervisor
(see MANIFEST.md for the strings). ESPHome / Home Assistant and Debug are off until you enable them in Settings.
## 6. Go back
Flash the factory image of the earlier release you want (step 3). This replaces the bootloader, partition table and application.
To keep settings, write only that release's `firmware-*.bin` at `0x10000` as in step 4.
