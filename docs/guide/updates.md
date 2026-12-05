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
the `build_flags` of your environment. Pointing a build at the upstream project
`OpenSurface/SonosESP` shows its releases and lets you install them by hand, but
does not install them automatically unless you also build with
`-DAUTOUPDATE_ALLOW_UPSTREAM=1`. In that case the Update screen says so under
the switch.

### Publishing a release so panels pick it up

The current version is 2.5.0 (`FIRMWARE_VERSION` in `include/ui_common.h`).
A panel offers an update only when the latest release in `NickBNY/MusicHA-ESP32`
has a strictly higher version, for example 2.5.1 or 2.6.0. A re-published 2.5.0
or a lower version is never offered. Panels on 2.4.1 are offered 2.5.0.

`.github/workflows/auto-release.yml` builds and publishes the release:

1. Change the version in three places and keep them equal: `version.json`,
   `FIRMWARE_VERSION` in `include/ui_common.h` and `"version"` in each
   `web-installer/manifest-*.json`. `python scripts/bump_version.py 2.5.1` edits
   all of them. The workflow stops before publishing if they differ.
2. Commit and push to `main`. The workflow runs when `version.json` changes on
   `main`. It needs no secrets other than the built-in `GITHUB_TOKEN`.
3. It builds the three screen variants and creates the release `v<version>`
   with `firmware-4inch.bin`, `firmware-4inch-r3.bin` and `firmware-7inch.bin`
   as assets. It skips the build if that release already exists.
4. Panels find it on their next daily check, or at **Settings → Firmware
   Update → Check for Updates**.
5. The workflow fills the release body with GitHub's generated notes. To use
   the hand-written notes instead, replace the body afterwards, for example
   `gh release edit v2.5.0 --notes-file docs/RELEASE_NOTES_2.5.0.md`.

A release must be the repository's **latest** release (not a draft and not a
pre-release) and carry the asset for each screen, or panels will not find it.

If `main` is protected, merge the version change through a pull request. The
workflow runs after the merge. The workflow declares `contents: write`
itself, so no repository setting is needed to create the release.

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
