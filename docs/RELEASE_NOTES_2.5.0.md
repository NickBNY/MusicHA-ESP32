# MusicHA v2.5.0

Panels on 2.4.1 are offered this update automatically (Stable channel), or from
**Settings → Firmware Update → Check for Updates**.

**None of this release has been run on hardware yet.** Everything below was
built for all four targets and the host unit tests pass (474 of 474), but no
panel has run it. Please report what you see.

## New

- **Plex** as a music source: **Settings → General → Plex**, then browse and play
  from Sources.
- **Album art opens Sources** in every theme.
- **Volume ring** on the Amber player. Drag around the ring to set the volume.
  Tap the middle to step through the group and then each speaker, with its name
  shown, and set that speaker's own volume.
- **Volume feedback**: a glow while dragging, a spinner until the speaker
  confirms, a flash when it has, and a shake with *Speaker did not respond* on
  failure. Changes are coalesced while you drag, sent with the group volume call
  for groups, and confirmed by reading the speaker back.
- **Group picker**: the Groups button at the top of the Amber player opens one
  row per speaker. Tap to add or remove; the row shows *Joining...* or
  *Leaving...* until the speakers confirm.
- **Clock, date and weather** above the artwork while music plays (Amber).
- **Wi-Fi indicator**: four bars at the top right, *No Wi-Fi* when down (Amber).
- **Wi-Fi restart rule**: with saved credentials, 180 s without Wi-Fi shows a
  10 s countdown and restarts the panel. Not during updates or Wi-Fi setup, not
  within 2 minutes of a touch, at most twice in 6 hours.
- **ESP32-P4 v1.3**: own build target `esp32_4inch_v13` (published as
  `firmware-4inch.bin`), 360 MHz CPU as the v1.x chips allow, and a boot check
  that shows *Wrong firmware for this chip* instead of crashing on an image for
  the other chip family.
- **Optional UPnP event subscriptions**, off by default. Turn on in a build with
  `-DSONOS_EVENTS_DEFAULT_ON=1`; there is no Settings switch yet.

## Changed

- **Idle efficiency.** Screen timers pause while dimmed or on the clock; polling
  slows to 1.5 s when nothing plays and the panel is idle; lyrics are fetched on
  wake; label text is written only when it changes; the queue is stored in PSRAM
  only when used. While music plays, the play/pause state is read every third
  poll, so **a pause made from another app can take about 3 s to show**.
- **Screen refresh is up to 30 FPS** (was 60). Animations are a little less
  smooth.
- Anonymous stats stay **on by default** (firmware version and screen size, sent
  once at startup to the upstream project's counter). Switch:
  **Settings → General → Anonymous stats**.
- No camera code is included.

## Build option, off by default

LVGL's software drawing code can be compiled at -O2 with `lvgl_sw_o2 = 1` under
`[release_opts]` in `platformio.ini`. It is **off** because it costs 21 to 32 KB
of internal SRAM, the memory the Wi-Fi link needs for DMA, and the speed gain is
unmeasured. Measured on the 4" build: +32,360 B internal SRAM and +37,952 B
firmware for the shipped flag set; +20,968 B and +24,912 B with `-fno-inline`.
The change was approved in principle assuming no memory cost; after the measured cost was shown, the owner chose to ship it off. Turning it on (one flag) needs a hardware soak that watches free DMA first.

## Not verified on hardware

- Every item above, including layout and touch on both panel sizes.
- Plex browsing and playback against a real Plex server.
- Volume ring, per-speaker volume and the confirmation states with real groups.
- Group picker join and leave.
- The Wi-Fi restart rule and countdown.
- Boot and the chip check on v1.3 and v3.x chips. The 7" build has never run on
  a panel.
- Whether the idle changes reduce crashes. The savings are estimates.
- UPnP event subscriptions (off by default).
- The update from 2.4.1 to 2.5.0 on a real panel.
