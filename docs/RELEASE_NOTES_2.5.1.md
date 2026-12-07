# MusicHA v2.5.1
Panels on 2.5.0 are offered this update automatically (Stable channel), or from
**Settings → Firmware Update → Check for Updates**.
**None of this release has been run on hardware yet.** It was built and the host
unit tests were run, but no panel has run it. Please report what you see.
## New
- **Playing favorite highlight**: the favorite that is playing is highlighted
  in the favorites on the Amber player.
- **20 s verify and revert**: after you pick a favorite, the panel waits up to
  20 s for it to play. If it does not, it goes back to what played before. It
  does not revert while the Sonos cannot be reached.
- **Truthful play/pause button**: the button shows the state the Sonos reports,
  so a play or pause from another app shows on the panel. Polling is faster for
  this.
- **Grey-out with no communication**: when the panel has no communication with
  the Sonos, the play/pause button is greyed out.
## Unchanged defaults
- LVGL `-O2` stays **off** by default (`lvgl_sw_o2` in `platformio.ini`). It
  costs 21 to 32 KB of internal SRAM, which the Wi-Fi link needs for DMA.
- The anonymous stats ping to the upstream project's counter stays **on** by
  default (firmware version and screen size, sent once at startup). Switch:
  **Settings → General → Anonymous stats**.
## Not verified on hardware
- Favorite highlight on real favorites, including after a pick from another app.
- The 20 s verify and revert, including the revert target.
- Play/pause following the Sonos, and the grey-out when the Sonos is unreachable
  or the network is down.
- The update from 2.5.0 to 2.5.1 on a real panel.
- Everything listed as unverified in the 2.5.0 notes that was not exercised since.
