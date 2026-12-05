# Amber player ring, top clock, Wi-Fi badge, group button: design note

Layout, animation and touch feel are unverified on hardware. Everything below is
arithmetic and host-tested logic only.

## Panels

800x480: SX = 1, SY = 1, SMIN = 1. 1024x600: SX = 1.28, SY = 1.25, SMIN = min = 1.25.
`font_text_48`/`32`/`20` have the same size on both panels. `font_text_14` goes 14 -> 16 and
`font_text_12` goes 12 -> 16 (ui_fonts.cpp), so text boxes are derived from
`lv_font_get_line_height`, not fixed. Numbers below are written "800x480 / 1024x600".

## Decisions

1. Top clock: one shared builder and one shared paint function (`ApClock`) instantiated twice
   (over the art, and on the shelf). Same widgets, fonts, formatting, `amberSky()`, `clock_12h`,
   hidden when `!(clock_weather_enabled && clock_wx_valid)`. Temperature prints a bare `%d` plus
   the degree sign, exactly like the shelf: `clock_wx_temp` is already in the unit chosen by
   `clock_wx_fahrenheit`. The old compact strip is deleted.
2. Visibility: the top clock shows while playing (2 s grace, `AP_STRIP_GRACE_MS`). The shelf clock
   shows only when `amber_shelf_clock` is on and the top clock is hidden. Never two clocks at once.
3. Wi-Fi: own sampler in `src/screens/ui_wifi_badge.cpp` (one-shot task every 5 s, only when
   `sonosSyncIdle()`, guard self-heals after 15 s). `net_supervisor` is not reused because it
   calls `WiFi.RSSI()` and belongs to another workflow. The LVGL timer reads `WiFi.status()` and a
   volatile sample only. No `WiFi.RSSI()` on the LVGL task.
4. Album tap: `ev_album_tap` loads `scr_sources` for every theme and play state. Back is the
   settings rail close button (`ev_back_main`, loads `scr_main`).
5. Volume ring: custom touch on a display-only `lv_arc`. A transparent clickable square catches
   PRESSED/PRESSING/RELEASED. Angle math lives in `include/ui_volume_ring_logic.h`. The arc uses
   `lv_arc_set_bg_angles(135, 45)` (270 degree sweep, gap at the bottom).
6. Placement: ring in the right column, right aligned, y 252..400. The recents grid narrows to the
   left of the ring, giving 2 x 3 tiles. Mute is a 32 px button in the ring's bottom gap.
   `slider_vol` and `btn_mute` stay created and parked off-canvas.
7. Centre tap cycles group -> member 1..n -> group, returns to the group after 8 s idle. One
   speaker: shows the speaker, no cycling. Indicator is "n/m" text only.
8. Group button: the header Groups chip becomes a button with a count badge opening the Rooms
   overlay in GROUP mode. Rows toggle membership off-thread with pending -> confirmed/failed. The
   selected speaker's row is locked. An "Advanced groups" footer keeps the old screen reachable.
9. Adapter: `src/screens/ui_sonos_adapter.h/.cpp`, namespace `uiso`, maps one to one onto the
   SonosController volume pipeline (`groupMembers`, `groupVolume`, `setGroupVolume`,
   `deviceVolume`, `setDeviceVolume(idx, v)`, `volumeState(idx)`, `requestVolumeRefresh`).
   A member target writes that speaker only (RenderingControl on the speaker); the group target
   writes the group volume. `deviceVolume(idx)` is -1 while a grouped speaker has not been read,
   which the ring treats as unreadable. Confirmation is per target: `vring::feedStep` accepts the
   controller's CONFIRMED only when the speaker's own reading is available, ends at once on the
   controller's FAILED, and otherwise times out to FAILED after `VOL_TIMEOUT_MS`. An unreadable
   target is never shown as CONFIRMED. The ring calls `requestVolumeRefresh()` on release and on
   every centre-tap cycle.
## A. Top clock block (art square, SMIN)

x 0, y 0, w SMIN(344) = 344 / 430, h SMIN(96) = 96 / 120. Background AMB_BG at LV_OPA_70,
pad_hor SMIN(20) = 20 / 25, pad_top SMIN(8) = 8 / 10. Time row `lh(font_text_48)` = 56 / 56, gap 2,
date caption `lh(font_text_12)` = 15 / 18. Stack: 8+56+2+15 = 81 <= 96 (800x480); 10+56+2+18 = 86
<= 120 (1024x600). Seconds groove and fill sit 6 above the bottom edge: y 90 / 112.5, width
304 / 380. Horizontal: time "12:45" about 145 + AM/PM about 30 + gap 8 = 183, weather column about
56, total about 240 of 304 / 380. The block covers 96/344 = 28% and 120/430 = 28% of the art top.
It is non-clickable, so an art tap still reaches `img_album`. Shelf clock geometry unchanged
(SX(344) wide, SY(136) tall at SY(344)).

## B. Wi-Fi badge

Parent `scr_main`, above the panels, under the overlays. Header chips occupy y 18..62 / 22.5..77.5;
the badge uses the strip above. Bars 4 wide, gap 2, heights 4, 7, 10, 13, bottom edge at y 16:
y 3..16 / 3.75..20, clear of the header top (18 / 22.5) by 2 / 2.5 px. Right edge SX(778) =
778 / 995.8; bar group 22 wide: x 756..778 / 945..996. "No Wi-Fi" caption (`font_text_12`, lh
15 / 18) right aligned ending 6 left of the bars: x about 694..750 / 888..960, y 1..16 / 1..19. The
gear chip (x 734..778, y 18..62, `ext_click_area(8)`) reaches up to y 10 and overlaps the badge by
6 px, so the badge is non-clickable and the tap goes to the gear. The clock block ends at x 344 /
430 and the room pill starts at 370 / 473.6, so nothing else shares x 694..778 above y 18.

## C. Group header button

Chip slot x 626..670, y 18..62 (SMIN d = 44 / 55). Count badge: 18 px circle (SMIN) at chip x + 30 =
656..674, y 14..32 (14 / 17.5). The queue chip starts at x 680, 6 px clear. The Wi-Fi caption
starts at x 694, 20 px clear, and ends at y 16 while the badge top is 14, with disjoint x ranges.
Text `font_text_12`, "9+" cap, gold fill when n >= 2, AMB_RAISED / AMB_TEXT2 when 1.

## D. Volume ring

D = SMIN(148) = 148 / 185, arc width SMIN(14) = 14 / 17.5, inner diameter 120 / 150. Right edge at
SX(778), top at SY(252): x 630..778, y 252..400, centre (704, 326) on 800x480; x 811..996, y
315..500 on 1024x600. Clearances: progress slider y 206 plus knob (about 218) and time row bottom
236 (295) leave 16 / 20 px above the ring. The bottom band starts at y 432 (540), so 32 / 40 px
below. Grid: W = SX(408) - D - SX(14) = 408-148-14 = 246 / 522-185-18 = 319; cols =
(W+gap)/(minW+gap) = (246+6)/(118+6) = 2 and (319+7)/(151+7) = 2; 3 rows; tile_w 120 / 156. The grid
spans x 370..616 / 474..793 and the ring starts at x 630 / 811: 14 / 18 px gap. Centre text: name
`font_text_14` (lh 17 / 18), number `font_text_32`, indicator `font_text_12`; stack about 17+38+15 =
70 inside the 120 / 150 inner disc, offset 8 up. Mute button 32 x 32 (SMIN) centred at x 704,
y = cy + 52 = 378 (bounds 362..394 versus ring bottom 400), inside the gap (chord at r = 67 is
2 x 67 x sin45 = 95 wide; arc ends at y = cy + 47). Hit slop: accept radius in [r_in - 6,
r_out + 10]; centre tap zone is radius < r_in - 6.

## E. Hit math (`vring`)

`angleDeg(dx, dy)` = atan2 in degrees normalised to [0,360), y down (clockwise positive, 0 = 3
o'clock). start 135, sweep 270. rel = (a - start) mod 360. rel <= sweep: value = round(rel x 100 /
sweep). rel in the gap: value = 100 if prev >= 50 else 0 (never wraps). Jump guard: |new - prev| >
40 in one sample while dragging clamps to the end nearest prev. Jitter: ignore |new - prev| < 2
unless new is 0 or 100. Send throttle: one send per 120 ms while dragging plus the final value on
release. Volume confirmation reuses `action_fb` timings: CONFIRMED_MS 700, FAILED_MS 1800, and a
6000 ms timeout.

## F. Adapter decision

See decision 9. No UI change in the logic and adapter step.

## G. Volume feedback on the panel

Every volume change gets visible feedback: ring drag, tap-cycled per-speaker target, group versus
member, mute, and relative steps. State lives in `vring::RingFeedback` (framework-free, host-tested
in test_volume_ring). The one 200 ms ring timer reads it and paints. All effects are finite or loop
only while PENDING, which `VolConfirm` ends within 6000 ms.

1. Instant local response (DRAG): ring fill, big centre number and target name follow the finger
   with no wait, plus a glow on the active arc end (`glow()`).
2. Pending (PENDING, from release until the speaker confirms): thin spinner sweep on the ring
   (`spinnerDeg`, 1200 ms per turn) and the centre number pulsing (`pulse`, 600 ms triangle). The
   confirmation comes from `uiso::volumeState(idx)` (pending/confirmed/failed per target) combined
   with the speaker's own reading in `vring::feedStep`.
3. Confirmed (CONFIRMED): ring flash fading over `action_fb::CONFIRMED_MS` (700 ms, `flash`) and the
   number settles on the speaker's own reading.
4. Failed (FAILED, `action_fb::FAILED_MS` 1800 ms hold): shake (`shakeDx`, 320 ms, +/-4 design px
   scaled with SX), dimmed ring, small text "Speaker did not respond", and the value snaps back to
   the speaker's real reading.
5. Per-speaker: `FeedbackSet` keeps one machine per target (slot 0 group, slot k+1 member k), so a
   tap-cycled member shows its own name with its own pending/confirmed state.
6. Mute (`beginMute`, tolerance 0 on the 1/0 mute reading) and relative steps (`beginRelative`,
   shown at once, clamped 0..100) use the same machine.

Painting rules for FEAT-003: no new colour literals (AMB_* only); flash uses AMB_ACCENT, failure
text uses the existing error/dim palette entry; the error text sits in the free line under the
number, `font_text_12`, one line, bounded width. The shake moves the ring group by `SX(shakeDx)` and
returns to 0 when it ends.

## Sources note

The art tap target is `scr_sources`. The Plex row is added by another workflow. Back is the
settings rail close button.
