# Everything it does

## Playback

- **Full transport control** — play and pause, skip, previous, shuffle, repeat, volume and mute
- **Multi-room** — switch between Sonos zones, with live indicators showing which rooms are playing
- **Speaker groups**: create and break groups from the panel. On the Amber player, the Groups button at the top opens a group picker over the player: one row per speaker with a check mark, tap a row to add or remove that speaker, and the row shows *Joining...* or *Leaving...* until the speakers confirm it
- **Volume ring**: on the Amber player, volume is a ring you drag your finger around. Tap the middle of the ring to step through the group and then each speaker in it; the ring shows the speaker's name and sets that speaker's own volume. Each change shows its state: a glow while you drag, a spinner while the speaker has not confirmed, a short flash when it has, and a shake with *Speaker did not respond* when it fails. Changes are sent the way the Sonos app sends them: one group volume call for the group, coalesced while you drag, and confirmed by reading the speaker back
- **Complete library browsing** — every source your speaker exposes, not a fixed list. See [Music sources](/guide/sources)
- **Favourites from any service** — anything saved in the Sonos app plays from the panel, Spotify and YouTube Music included, with no login on the device
- **Line-in and TV audio** — dedicated screens when a soundbar is on TV input or something is plugged into the analogue input
- **Playing favorite highlighted**: the favorite that is playing is highlighted on the Amber player
- **Verify and revert**: after you pick a favorite, the panel waits up to 20 s for it to play. If it does not, it goes back to what played before. It does not revert while the speaker cannot be reached
- **Truthful play/pause**: the button shows the state the Sonos reports, so a play or pause from another app shows on the panel. When the panel has no communication with the Sonos, the button is greyed out
- **Plex** — play music from a Plex Media Server on your network through your Sonos speakers, from **Settings → General → Plex**. See [Music sources](/guide/sources)
- **Album art opens Sources**: touching the album art opens the Sources screen, Plex included, in every theme
- **Sleep timer** — the Sleep button at the bottom of the player stops the music after 15 to 90 minutes, with +15 and Turn off. It uses the speaker's own timer, so one set by voice or in the Sonos app shows up on the panel as well. On all three player themes

## On screen

- **Album art** — decoded by the ESP32-P4's hardware JPEG unit, with PNG and progressive-JPEG support, and the dominant colour pulled out to tint the rest of the screen
- **Synced lyrics** — time-synced from [LRCLIB](https://lrclib.net/), following the track, hiding themselves when there are none, and colour-matched to the artwork. Cued to the millisecond, so a line lands on its beat rather than up to a second late
- **A progress bar that actually moves** — the speaker only reports its position once a second, and only when asked, so the bar used to advance in steps. The panel now keeps its own clock between readings and interpolates, while still deferring to the speaker: a seek from the Sonos app is picked up within one poll
- **Accented characters everywhere** — titles, artists, lyrics, menus, dropdowns and the on-screen keyboard all render Latin-1 and Latin Extended-A properly, so Beyoncé, Björk and Sigur Rós look right instead of losing their accents
- **Clock, date and weather on the player**: while music plays, the Amber player shows the time, date and current weather above the artwork, in the same style as the clock shelf at the bottom
- **Wi-Fi indicator**: four signal bars at the top right of the Amber player, and *No Wi-Fi* with a slash when the link is down
- **Weather** — current conditions and a 6-hour forecast from [Open-Meteo](https://open-meteo.com/), no API key needed. Metric shows °C and km/h; Imperial shows °F and mph
- **Time zone and units from your location**: the panel picks its time zone and Imperial or Metric from the public IP address, and you can override either by hand. See [Clock settings](/guide/clock-settings)
- **Three player themes and five clock faces** — see [Themes](/guide/themes)
- **Auto-dim** — configurable idle timeout and dimmed brightness, down to 1% on the 4-inch. While the clock screensaver is showing, a new track no longer lights the screen up
- **Night hours** — **Settings → Display** sets a window where the panel rests darker, or fully off, with its own touch-wake brightness. The first touch at night brings the screen up without dismissing the clock, so checking the time in the dark does not throw you into the player
- **Clock screensaver** — takes over when idle, with an optional photo background. It never replaces the player while music is playing, and it closes on its own when playback starts. The Amber face also shows when a sleep timer will stop the music
- **Battery levels** — Move and Roam show their charge in the Speakers, Groups and Rooms lists and on the player itself, on all three themes: green from 50%, yellow below that, red and blinking under 20%

## Under it

- **Two panel sizes, one codebase** — the 4-inch and 7-inch builds come from the same source. Type and spacing scale to the panel rather than being written twice
- **Updates over the air** — from the panel itself, on a stable or nightly channel, resuming rather than restarting if a download is interrupted
- **Browser installer** — flash over USB from Chrome, Edge or Opera, no toolchain to install
- **Settings survive updates** — Wi-Fi credentials and every preference live in flash and are kept across reboots and firmware upgrades
- **Network supervisor**: watches Wi-Fi, the router, the speaker and the panel's own network tasks, and repairs in steps, gentlest first: reconnect Wi-Fi, restart the radio, find the speakers again, restart the Sonos tasks, and only then restart the panel. **Settings → General** shows its status
- **Wi-Fi restart rule**: with saved Wi-Fi credentials, a panel that stays disconnected for 180 seconds shows a 10 second countdown and restarts. Never without saved credentials, never during an update or Wi-Fi setup, not within 2 minutes of a touch, and at most twice in 6 hours. See [Troubleshooting](/TROUBLESHOOTING#if-wi-fi-does-not-connect-the-panel-restarts)
- **ESP32-P4 v1.3 support**: a named build (`esp32_4inch_v13`) for v1.3 silicon, CPU clock at the 360 MHz the v1.x chips allow, and a check at boot that shows *Wrong firmware for this chip* instead of crashing when an image for the other chip family is installed. The updater downloads the build that matches the chip
- **Lighter when idle**: while the screen is dimmed or the clock is showing, screen timers pause, the speaker is asked less often when nothing is playing, and lyrics are fetched on wake instead of while dimmed. While music plays, the play/pause state is read every third poll instead of every poll (a pause from another app can take about 3 seconds to show). The screen redraws at up to 30 frames per second instead of 60
- **UPnP event subscriptions (optional, off)**: the panel can subscribe to the speakers' change events instead of only polling. Off by default; a build turns it on with `-DSONOS_EVENTS_DEFAULT_ON=1`. There is no Settings switch in this release
- **Home Assistant**: the panel appears in Home Assistant as an ESPHome device. With **Allow Home Assistant control** on, Home Assistant can play music, pick rooms and favorites and change volume over an encrypted connection. See [Home Assistant](/guide/home-assistant)
- **Anonymous stats**: on by default, the panel sends its firmware version and screen size once at startup to the upstream project's counter, with no ID and no location. Switch it off at **Settings → General → Anonymous stats**
- **Restart history** — **Settings → General** lists the last eight restarts and why each happened, so a panel that restarted overnight can say why
- **Open source** — MIT licensed, [on GitHub](https://github.com/NickBNY/MusicHA-ESP32)

## Not supported

Worth being straight about the edges:

- **Searching a streaming service's catalogue.** You cannot browse all of Spotify from the panel. Save what you want in the Sonos app and it appears here.
- **Other ESP32 boards.** The firmware targets specific GUITION hardware, see [Hardware](/guide/hardware).
- **5 GHz Wi-Fi.** The radio is 2.4 GHz only.
