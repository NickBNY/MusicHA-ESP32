# MusicHA v2.6.0
Panels on 2.5.1 are offered this update automatically (Stable channel), or from
**Settings → Firmware Update → Check for Updates**.
**None of this release has been run on hardware.** It was built and the host
unit tests were run, but no panel has run it, and Home Assistant control has
not been tried against a real Home Assistant installation. Please report what
you see.
## New
- **Wi-Fi that stays put**: the saved Wi-Fi password is kept across restarts and
  updates. A new password is saved only after the panel has joined that network,
  so a failed try never overwrites the working one. **Use previous** restores the
  prior network. **Settings → WiFi → Reconnect** drops the link and rejoins in
  one tap. Wi-Fi power save and low-power modes are never enabled
  (`WIFI_PS_NONE`). A **Restart** button sits at the foot of the left rail on
  every settings page (tap, then confirm within 5 s).
- **Sonos link reliability**: the panel tracks a link state for the speaker (OK,
  Slow, Reconnecting, Lost) and no longer calls a speaker lost after one failed
  request. It confirms a loss with a second kind of request, backs off retries
  from 1 s up to 30 s, and the network supervisor no longer cycles Wi-Fi or
  restarts the panel because one speaker is silent. **Settings → General** shows
  the speaker link next to the network. Six diagnostic entities
  (`speaker_link`, `link_age`, `link_losses`, `link_reconnects`,
  `link_probe_fails`, `link_resolves`) are listed in Home Assistant when Debug
  information is on. See [Troubleshooting](TROUBLESHOOTING.md#losing-the-sonos-speaker).
- **Player relayout (Amber)**: a larger volume ring sits above the tiles. While
  music plays the clock is on top and the artwork is under it, without overlap.
  When nothing is selected or playing, the favorites take the place of the
  artwork.
- **Time zone and units from your location**: the panel looks up its public IP
  address at ip-api.com (plain HTTP) to pick a time zone and Imperial or Metric.
  Either can be set by hand and a manual choice always wins. A switch turns the
  lookup off. See [Clock settings](guide/clock-settings.md) and
  [Privacy](../PRIVACY.md).
- **Home Assistant control over ESPHome**: with **Allow Home Assistant control**
  on, Home Assistant can play music (media player, favorites, recents, media
  URL), pick the room, and set group and room volume. Control needs the
  encrypted ESPHome connection (Noise NNpsk0) with a key generated on the panel;
  unencrypted clients are refused while control is on. The read-only sensors
  remain available without control. See [Home Assistant](guide/home-assistant.md).
## Things to know
- The Noise implementation is this project's own code and has had no outside
  review. Use control only on a home network you trust.
- The encryption key is stored unencrypted in the panel's flash.
- The ip-api.com lookup is on by default. Turn off **Look up location from IP**
  in **Settings → Clock → Location & units** to stop it.
- Wi-Fi never sleeps, which costs a few hundred milliwatts more than modem sleep.
- ESPHome, Debug and UPnP event subscriptions keep their earlier defaults.
## Unchanged defaults
- LVGL `-O2` stays **off** by default (`lvgl_sw_o2` in `platformio.ini`).
- The anonymous stats ping stays **on** by default. Switch: **Settings →
  General → Anonymous stats**.
## Not verified on hardware
Everything in this release. In particular:
- **Wi-Fi**: save, rollback and **Use previous** on a real network; Reconnect
  against a real router; the power-save setting in the radio.
- **Sonos link**: whether disconnects actually stop. The link logic is covered
  by host tests only; capture the log lines listed in the troubleshooting guide.
- **Layout**: the Amber relayout on the 4" and 7" panels (ring size, clock,
  artwork and favorites placement, no overlap), and the idle favorites view.
- **Location**: the ip-api.com lookup from a real network, the resulting time
  zone and units, and the manual override.
- **Home Assistant control**: not tried against a real Home Assistant. Tested
  only against a host build with a simulated Sonos and the aioesphomeapi client.
  Unverified: the Noise handshake time on the ESP32-P4, memory use and effect on
  album art downloads, a Sonos speaker fetching a media URL from Home Assistant,
  entity discovery and relisting, group mute state, and behavior when Wi-Fi drops
  while Home Assistant is connected.
- **Interactions**: the combined load of the link monitor, Home Assistant task,
  location lookup and the new layout on internal RAM.
- The update from 2.5.1 to 2.6.0 on a real panel.
- Everything listed as unverified in the 2.5.1 notes that was not exercised since.
## Checks run
Host unit tests (747 cases), `tools/ui_lint.py --strict`, cppcheck with the CI
flags, and builds of `esp32_4inch`, `esp32_4inch_r3`, `esp32_7inch` and
`esp32_4inch_v13`. These do not replace a test on a panel.
