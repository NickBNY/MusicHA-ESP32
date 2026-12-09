<div align="center">

# SonosESP

**A touchscreen Sonos controller for ESP32-P4.**

A wall-mount or desktop remote for Sonos speakers: album art, synced lyrics, full library browsing, multi-room control, weather and five screensaver clock faces — on a 4″ or 7″ panel, with over-the-air updates.

[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](https://opensource.org/licenses/MIT)
[![PlatformIO](https://img.shields.io/badge/PlatformIO-Ready-blue.svg)](https://platformio.org/)
[![GitHub Downloads (all releases)](https://img.shields.io/github/downloads/NickBNY/MusicHA-ESP32/total?style=flat-square&logo=github&label=Downloads)](https://github.com/NickBNY/MusicHA-ESP32/releases)
[![GitHub Release](https://img.shields.io/github/v/release/NickBNY/MusicHA-ESP32?style=flat-square&logo=github&label=Latest%20Release)](https://github.com/NickBNY/MusicHA-ESP32/releases/latest)
[![GitHub Stars](https://img.shields.io/github/stars/NickBNY/MusicHA-ESP32?style=flat-square&logo=github&label=Stars)](https://github.com/NickBNY/MusicHA-ESP32/stargazers)


[![Ko-fi](https://img.shields.io/badge/Ko--fi-Support%20the%20project-ff5e5b?style=for-the-badge&logo=ko-fi&logoColor=white)](https://ko-fi.com/pizzapasta)

### [Install in your browser — no toolchain required](https://nickbny.github.io/MusicHA-ESP32/)

[Features](#features) · [Music sources](#music-sources) · [Themes](#player-themes) · [Screensaver](#screensaver-themes) · [Hardware](#hardware) · [Install](#installation) · [Setup](#first-time-setup) · [Troubleshooting](docs/TROUBLESHOOTING.md) · [Contributing](#contributing)

</div>

---

![SonosESP running on a GUITION ESP32-P4 touchscreen, showing album art and playback controls](docs/public/sonosESP.gif)

## Features

### Playback

- **Full transport control** — play and pause, skip, previous, shuffle, repeat, volume and mute
- **Complete library browsing** — every source the speaker exposes, not a fixed list. See [Music sources](#music-sources)
- **Multi-room** — switch between Sonos zones, with live indicators showing which rooms are playing
- **Speaker groups**: create and break groups from the panel. The Groups button at the top of the Amber player opens a group picker: tap a speaker to add or remove it
- **Volume ring**: drag around the ring on the Amber player to set the volume. Tap its middle to step through the group and each speaker in it, with the speaker's name shown. Each change shows whether the speaker confirmed it (spinner, then a flash; a shake and *Speaker did not respond* on failure)
- **Plex**: play music from a Plex Media Server on your network, from **Settings → General → Plex**. Touching the album art opens Sources, Plex included
- **Remembers your speakers** — the last room or group you picked is stored on the panel and restored at boot. The speaker list refreshes itself after boot and every 4 hours, only while the panel is idle, and a panel that knows no speakers scans again every 10 minutes
- **Favorites on the player** — the Amber player shows your top 6 Sonos Favorites under Play/Pause, and tapping the album art opens the full Favorites list
- **Playing favorite highlight and verify**: the favorite that is playing is highlighted on the Amber player. After you pick one, the panel checks for 20 s that it plays and otherwise goes back to what played before
- **Truthful play/pause**: the button follows what the Sonos reports, including changes from other apps, and is greyed out when the panel cannot reach the speaker
- **Line-in and TV audio** — dedicated screens when a soundbar is on TV input or a device is on analogue line-in
- **Sleep timer** — the Sleep button at the bottom of the Amber player stops the music after 15 to 90 minutes, with +15 and Turn off. It sets the speaker's own timer, so one set by voice or in the Sonos app shows on the panel too

### Display

- **Album art** — ESP32-P4 hardware JPEG decoder, with PNG and progressive-JPEG support, bilinear scaling and automatic dominant-colour extraction
- **Synced lyrics** — time-synced from [LRCLIB](https://lrclib.net/), with auto-hide and colour matching. The **Lyrics on/off** button under the artwork in the Amber player switches them without opening Settings
- **Accented characters throughout** — titles, artists, lyrics, menus, dropdowns and the on-screen keyboard all render Latin-1 and Latin Extended-A correctly (Beyoncé, Björk, Sigur Rós) rather than substituting plain letters
- **Three player themes** and **five screensaver faces** — see below
- **Queue and Rooms as overlays** — both open over the player instead of replacing it, so the transport stays reachable
- **Per-speaker volume** — adjust the selected room from the Speakers list or the Rooms overlay
- **Battery levels** — Move and Roam show their charge in the Speakers, Groups and Rooms lists and at the bottom of the Amber player: green from 50%, yellow below that, red and blinking under 20%
- **Clock, date and weather on the player**: shown above the artwork on the Amber player while music plays, and a **Wi-Fi indicator** with signal bars at the top right
- **Weather** — current conditions and a 6-hour forecast from [Open-Meteo](https://open-meteo.com/), no API key. The Imperial setting shows °F with wind in mph; Metric shows °C with km/h
- **Auto-dim** — configurable idle timeout and dimmed brightness, down to 1% on the 4″. While the clock screensaver is up, a new track no longer lights the screen

### System

- **Two panel sizes, one codebase** — 4″ and 7″ build from the same source, with type and spacing scaling to the panel rather than being authored twice
- **OTA updates** — install new firmware from the panel, on Stable or Nightly channels, with resumable downloads. **Auto-update** is on by default: the panel checks the NickBNY/MusicHA-ESP32 releases once a day and installs a newer **Stable** release after it has been idle for 5 minutes. On the Nightly channel it still checks and offers the update, but you install it yourself. Switch it off under **Settings → Update → Install updates automatically**
- **Browser installer** — flash over USB from Chrome, Edge or Opera; no toolchain required
- **Network supervisor and Wi-Fi restart**: repairs a lost network in steps, gentlest first. With saved credentials, a panel that stays off Wi-Fi for 180 s restarts after a 10 s countdown, at most twice in 6 hours
- **ESP32-P4 v1.3**: supported with its own build target (`esp32_4inch_v13`) and a boot check that refuses an image for the wrong chip family
- **Lighter when idle**: timers pause while dimmed or on the clock, polling slows when nothing plays, and the screen redraws at up to 30 FPS
- **Optional UPnP events**: off by default; build with `-DSONOS_EVENTS_DEFAULT_ON=1` to turn them on
- **Anonymous stats**: on by default: the firmware version and screen size are sent once at startup to the upstream project's counter. Switch at **Settings → General → Anonymous stats**
- **Restart history** — **Settings → General** lists the last eight restarts and why each happened, so a panel that restarted overnight can say why. See [Troubleshooting](docs/TROUBLESHOOTING.md#the-panel-restarted-on-its-own)

## Music sources

The Sources screen lists what your household actually has. It is built by asking the
speaker at runtime rather than from a hardcoded list, so a system with no music
share does not show an empty Music Library, and a container Sonos adds in future
appears without a firmware update.

| Source | Contents |
|---|---|
| **Music Library** | Artists, album artists, albums, genres, composers, tracks and imported playlists from your network share |
| **Music Shares** | The SMB/NAS shares indexed by Sonos |
| **Sonos Playlists** | Saved queues |
| **Favorites** | Everything saved in the Sonos app, including streaming-service playlists and mixes |
| **Internet Radio** | Radio stations and radio shows |
| **Queue** | What is queued right now |
| **Line-In** | Analogue input, on players that have one |

Browsing supports arbitrary nesting with a back arrow and a breadcrumb showing where
you are, so a deep path like Music Library → Artists → an artist → an album stays
navigable. Long lists load in pages rather than truncating, so a 500-track queue is
fully reachable.

**Streaming services.** Content you have saved — favourites and playlists from
Spotify, Apple Music, YouTube Music and others — plays directly, because the speaker
resolves it with credentials it already holds. SonosESP never asks you to sign in to
anything. Searching a service's full catalogue is not supported; add what you want in
the Sonos app and it appears here.

## Player themes

Switch in **Settings → General → Theme**. Adding one is a single registry entry — see [`src/ui_theme.cpp`](src/ui_theme.cpp).

| Theme | Look |
|---|---|
| **Amber** *(default)* | Flat warm panel with one gold accent. Artwork edge to edge down the left with a shelf beneath it for the next track or the synced lyric; every control permanently visible on the right, with the speaker's battery and the sleep timer along the bottom |
| **SonosESP** | The original: blurred album art fills the screen behind the player. The backdrop can be turned off in Display settings |
| **Immersive** | Full-bleed colour, compact header, and a large animated lyric stage where each line fades in |

> **Ambient was removed in v2.0.0.** Amber covers the same ground — a flat panel
> with the lyrics off the artwork — and does it to a drawn design. Devices set to
> Ambient move to Amber automatically; nothing else changes theme.

## Screensaver themes

The panel falls back to a clock after an idle timeout, but never while music is
playing; starting playback returns to the player. Switch faces in
**Settings → Clock → Theme**; each supports the optional photo background and the
weather overlay. Adding one is a single registry entry — see
[`src/clock_face.cpp`](src/clock_face.cpp).

| Theme | Look |
|---|---|
| **Amber** *(default)* | Hours over minutes with a seconds hairline, a weather column, a 6-hour rail, and the paused track in the corner. Matches the Amber player |
| **Horizon** | Centred clock over an ambient glow, one-line weather summary, 6-hour forecast as pill chips |
| **Orbit** | Clock alongside a live sun-path arc tracking real sunrise and sunset, forecast drawn as a temperature curve |
| **Monolith** | Hours stacked over minutes, a details column for humidity, wind, UV and sun times, and a forecast rail |
| **StandBy** | Oversized overlapping digits tinted from the current album art |

With a sleep timer running, the Amber face's now-playing line says when the music
stops: **UNTIL 22:15**. Touch the screen at any time to return to the player.

## Hardware

SonosESP runs on **GUITION ESP32-P4 + ESP32-C6 touchscreen boards**. Both panel sizes
build from the same codebase, and the installer and OTA select the right image
automatically (`firmware-4inch.bin` / `firmware-7inch.bin`).

![GUITION JC4880P443C ESP32-P4 touchscreen development board](docs/public/panel.png)

| | **4″ — stable** | **7″ — beta** |
|---|---|---|
| **Board** | GUITION JC4880P443C | GUITION JC1060P470C |
| **Display** | 800×480, ST7701 (MIPI DSI) | 1024×600, JD9165 (MIPI DSI) |
| **Touch** | GT911 capacitive (I²C) | GT911 capacitive (I²C) |
| **MCU** | ESP32-P4, 400 MHz dual-core RISC-V | ESP32-P4, 400 MHz dual-core RISC-V |
| **Wi-Fi** | ESP32-C6 via ESP-Hosted | ESP32-C6 via ESP-Hosted |
| **Flash / PSRAM** | 16 MB / 32 MB OPI | 16 MB / 32 MB OPI |
| **Interface** | USB-C | USB-C |

> This firmware targets these specific GUITION boards and will not run on other ESP32
> boards without significant changes.
>
> The 4″ is the production target. The 7″ is **beta**: it builds from the same source
> and runs on hardware, but has had considerably less testing. GUITION also ship two
> different LCD panels under the same 7″ product code — a first-boot wizard detects
> which one is fitted. See [docs/MULTI_SCREEN_SUPPORT.md](docs/MULTI_SCREEN_SUPPORT.md).

## Installation

### Web installer (recommended)

1. Open the [web installer](https://nickbny.github.io/MusicHA-ESP32/)
2. Choose your screen size — 4″ (stable) or 7″ (beta)
3. Connect the board over USB-C
4. Select **Install** and pick the serial port
5. Unplug and replug when it finishes, then set up Wi-Fi on screen

> Requires Chrome, Edge or Opera on desktop — these support Web Serial. Firefox and
> Safari do not.

### Build from source

```bash
git clone https://github.com/NickBNY/MusicHA-ESP32.git
cd MusicHA-ESP32
pio run -e esp32_4inch -t upload      # 4" board
pio run -e esp32_7inch -t upload      # 7" board
```

### OTA updates

Once installed, the panel updates itself: **Settings → Firmware Update → Check for
Updates**. Choose Stable or Nightly in the channel dropdown; the device selects the
correct build for its own panel.

Panels follow the releases of this repository. A release is offered only when its
version is strictly higher than the running one (2.6.0 is offered to 2.5.1). To
publish one, see [Publishing a release](docs/guide/updates.md#publishing-a-release-so-panels-pick-it-up).

Interrupted downloads resume rather than restarting. If a transfer stalls, the panel
reconnects and continues from the byte it reached, so an unreliable connection no
longer means starting the image again. `Resuming from 47%…` is the recovery working —
let it run. See [Troubleshooting](docs/TROUBLESHOOTING.md#updates-fail-or-stop-partway)
if it still fails.

## First-time setup

1. **Power on** — the Wi-Fi setup screen appears if nothing is configured
2. **Wi-Fi** — select *Scan*, choose your network, enter the password on the on-screen keyboard
3. **Find speakers** — *Settings → Speakers → Scan*
4. **Play** — select a room

Wi-Fi credentials and all settings are stored in NVS and survive reboots and firmware
updates.

## Troubleshooting

Device not appearing over USB? Update stopping partway? Blank screen after an update?

**→ [docs/TROUBLESHOOTING.md](docs/TROUBLESHOOTING.md)**

The two that catch people out most often:

- **The board has two USB-C ports** and only one talks to a computer. If nothing
  appears on your PC, try the other port first.
- **Wi-Fi is 2.4 GHz only.** A combined 2.4/5 GHz network using one name is a common
  reason setup fails.

## Architecture

- **UI framework** — LVGL 9.6, with resolution-relative scaling (`ui_scale.h`) so one layout serves both panels
- **FreeRTOS tasks** — separate tasks for UI, album art, lyrics, Sonos polling, touch sampling and the clock background
- **Thread safety** — mutex-protected shared state; all LVGL work happens on the UI thread
- **Memory** — PSRAM for artwork, lyrics and photo buffers; internal DMA SRAM reserved for Wi-Fi and TLS
- **Network** — SOAP over HTTP for Sonos control, HTTPS for lyrics and weather, SSDP for discovery
- **Image pipeline** — hardware JPEG decode, software PNG and progressive-JPEG fallback, fixed-point bilinear scaling
- **Reliability** — layered SDIO crash defences serialise network access

Release process: [RELEASE.md](RELEASE.md)

## Contributing

Contributions are welcome — please read [CONTRIBUTING.md](.github/CONTRIBUTING.md).

Found a bug, or want a feature? [Open an issue](https://github.com/NickBNY/MusicHA-ESP32/issues).

## Community builds

Real SonosESP installs — kitchens, offices, studios, dorm rooms.

**Share yours:** open a [Show off your build](https://github.com/NickBNY/MusicHA-ESP32/issues/new?template=showcase.yml) issue with a photo.

<!-- showcase-start -->

<table>
  <tr>
    <td align="center" width="50%">
      <a href="https://github.com/OpenSurface/SonosESP/issues/97"><img src="https://github.com/user-attachments/assets/26036636-6b42-44ce-bb5c-498b7dfd2936" width="380" alt="4-inch SonosESP with a Brennan B3 jukebox"/></a><br>
      <sub><b>Living room · Brennan B3 Jukebox</b><br>Sonos Beam 2 + 2 Symfonisk frames · <a href="https://github.com/johnhenrick3-cpu">@johnhenrick3-cpu</a></sub>
    </td>
    <td align="center" width="50%">
      <a href="https://github.com/OpenSurface/SonosESP/issues/96"><img src="https://github.com/user-attachments/assets/ec17fe9a-abac-4a81-bd77-8aa3f73e2f0c" width="380" alt="4-inch SonosESP with a Brennan B2 jukebox"/></a><br>
      <sub><b>Living room · Brennan B2 Jukebox</b><br>Sonos Era 300 · <a href="https://github.com/johnhenrick3-cpu">@johnhenrick3-cpu</a></sub>
    </td>
  </tr>
  <tr>
    <td align="center" width="50%">
      <a href="https://github.com/OpenSurface/SonosESP/issues/95"><img src="https://github.com/user-attachments/assets/d0f0d7e4-73a2-46f6-aeab-50cc429ea9e4" width="380" alt="7-inch SonosESP variant on a kitchen table"/></a><br>
      <sub><b>Kitchen table · 7&quot; variant <em>(beta)</em></b><br>Sonos Move 2 · <a href="https://github.com/johnhenrick3-cpu">@johnhenrick3-cpu</a></sub>
    </td>
    <td align="center" width="50%">
      <a href="https://github.com/OpenSurface/SonosESP/issues/94"><img src="https://github.com/user-attachments/assets/b7f5e037-3ea3-4802-8b7d-62adacd9078d" width="380" alt="4-inch SonosESP on a bedside table"/></a><br>
      <sub><b>Bedside table</b><br>Sonos Ray + 2 Symfonisk lamps · <a href="https://github.com/johnhenrick3-cpu">@johnhenrick3-cpu</a></sub>
    </td>
  </tr>
  <tr>
    <td align="center" colspan="2"><em>Want yours featured?</em> <a href="https://github.com/NickBNY/MusicHA-ESP32/issues/new?template=showcase.yml">Share a photo</a></td>
  </tr>
</table>

<!-- showcase-end -->

More builds and casual sharing in [Show & Tell](https://github.com/NickBNY/MusicHA-ESP32/discussions/categories/show-and-tell).

## Contributors

<a href="https://github.com/NickBNY/MusicHA-ESP32/graphs/contributors">
  <img src="https://contrib.rocks/image?repo=NickBNY/MusicHA-ESP32" alt="SonosESP contributors" />
</a>

- [@BaileyLawson](https://github.com/BaileyLawson)
- [@johnhenrick3-cpu](https://github.com/johnhenrick3-cpu)
- [@freeformz](https://github.com/freeformz)

## Support

If you find this project useful, you can support its development on Ko-fi.

[![Ko-fi](https://img.shields.io/badge/Ko--fi-Support-ff5e5b?style=for-the-badge&logo=ko-fi)](https://ko-fi.com/pizzapasta)

## License

MIT — see [LICENSE](LICENSE).

## Acknowledgments

- [LVGL](https://lvgl.io/) — the embedded graphics library behind the UI
- [PlatformIO](https://platformio.org/) — build system and toolchain
- [LRCLIB](https://lrclib.net/) — free synced-lyrics API
- [Open-Meteo](https://open-meteo.com/) — free weather API, no key required
- [LoremFlickr](https://loremflickr.com/) — photo backgrounds for the clock screensaver
- [ESP Web Tools](https://esphome.github.io/esp-web-tools/) — browser-based installer
- The Sonos UPnP/SOAP community for documenting the control interface

---

<div align="center">

[Troubleshooting](docs/TROUBLESHOOTING.md) · [Report a bug](https://github.com/NickBNY/MusicHA-ESP32/issues) · [Request a feature](https://github.com/NickBNY/MusicHA-ESP32/issues) · [Install](https://nickbny.github.io/MusicHA-ESP32/)

<sub>Sonos controller · ESP32-P4 touchscreen · DIY Sonos remote · smart home wall panel · LVGL · ESP32 music controller · Sonos display · album art · synced lyrics</sub>

</div>
