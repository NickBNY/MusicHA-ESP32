# Updating

The panel updates itself. You do not need a computer or the browser installer
again.

**Settings → Firmware Update → Check for Updates**

Pick **Stable** or **Nightly** in the channel dropdown. Stable is the default and
the right choice unless you want to help test.

The device knows its own screen size and downloads the matching build.

## Automatic updates

Automatic updates are on by default and only follow the **Stable** channel.

- The panel checks for a new release once a day. The first check runs 10 minutes
  after it starts. It only checks while nobody is touching the panel.
- When a newer release is found, the install starts after 5 minutes without a
  touch. Music playing does not delay it.
- The panel restarts once and installs the update during the next start.
- Each version is tried automatically once. If it fails, the panel keeps running
  and you can install it by hand from **Settings → Firmware Update**.
- The switch is at **Settings → Firmware Update**, under the version card.

### Where updates come from

This firmware checks the releases of `NickBNY/MusicHA-ESP32`
(`GITHUB_REPO` in `include/ui_common.h`).

- Only the **Stable** channel installs on its own. Nightly shows the update and
  you install it by hand.
- The install starts only when the panel is idle for 5 minutes.
- Each version is tried automatically once.
- An update is found only when the latest release has a higher version number
  (major.minor.patch) than the running firmware and carries the asset for your
  screen: `firmware-4inch.bin`, `firmware-4inch-r3.bin` or `firmware-7inch.bin`.
  A release without the matching asset is reported as "no build for this
  screen" and nothing is installed.

To follow a different repository, build with `-DGITHUB_REPO=\"owner/repo\"` in
the `build_flags` of your environment. Pointing a build back at the upstream
project `OpenSurface/SonosESP` shows its releases and lets you install them by
hand, but does not install them automatically unless you also build with
`-DAUTOUPDATE_ALLOW_UPSTREAM=1`. In that case the Update screen says so under
the switch.

::: warning Downloads are not certificate checked
The panel fetches update information and firmware over HTTPS but does not
validate the server certificate (`setInsecure`). Anyone who can intercept traffic
to github.com on your network could serve a firmware image. Turn the switch off
on a network you do not trust.
:::

## If an update stops partway

It resumes. If the transfer stalls, the panel reconnects and carries on from the
byte it reached, rather than starting the whole image again. Seeing
`Resuming from 47%…` means the recovery is working — let it run.

If it still fails, see
[Troubleshooting](/TROUBLESHOOTING#updates-fail-or-stop-partway).

::: warning Do not unplug during an update
If a flash is interrupted the board keeps the previous firmware and will boot
into it, but wait for the panel to restart on its own.
:::
