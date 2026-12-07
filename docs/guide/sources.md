# Music sources

The Sources screen lists what your household actually has. It asks your speaker
at startup rather than showing a fixed list, so you do not get an empty "Music
Library" if you have no music share, and anything Sonos adds later turns up
without a firmware update.

| Source | What is in it |
|---|---|
| **Music Library** | Artists, album artists, albums, genres, composers, tracks and imported playlists from your network share |
| **Music Shares** | The NAS or SMB shares Sonos has indexed |
| **Sonos Playlists** | Your saved queues |
| **Favorites** | Everything saved in the Sonos app |
| **Internet Radio** | Radio stations and radio shows |
| **Queue** | What is queued right now |
| **Line-In** | The analogue input, on speakers that have one |

## Streaming services

Anything you have saved in the Sonos app plays from the panel, **whatever
service it came from** — Spotify playlists, YouTube Music mixes, radio stations,
all of it.

You never sign into anything on the device. Your speaker already holds your
accounts and does the work; the panel just asks it to play.

::: info Searching a service's catalogue is not supported
You cannot browse the whole of Spotify from the panel. Save what you want in the
Sonos app and it appears here.
:::

## Plex

If you run a Plex Media Server on your network, the panel can play its music
through your Sonos speakers.

**Set up**

1. Open **Settings → General → Plex** and tap **Set up**.
2. Enter the server as `host` or `host:port` (for example `192.0.2.10:32400`),
   without `http://`. The port defaults to 32400.
3. Enter a Plex token if your server needs one. It can stay empty when the
   server allows your network without sign-in (Plex setting *List of IP
   addresses and networks that are allowed without auth*).
4. Tap **Save**, then **Test connection**. A **Plex** tile now appears on the
   Sources screen.

**Things to know**

- The panel talks to the server over **plain HTTP** only. In the Plex server
  settings under *Network*, set *Secure connections* to *Preferred* rather than
  *Required*, or the panel gets refused.
- Your **speakers must be able to reach the server** too: they fetch the audio
  from it directly.
- The panel adds the tracks to the speaker's queue. The address of each queued
  track and its artwork contains your token, so anyone who can read the
  speaker's queue can read the token. Use a token you can revoke.
- Browse by library (artists, albums, recently added) or playlists. Tap an
  album to play it now, tap **+** to add it to the queue, or press and hold an
  album to see its tracks.
- Not supported: search, and more than 60 tracks per play. Files the speaker
  cannot decode are sent through the server's transcoder.

## Getting around

Browsing goes as deep as you need, with a back arrow and a breadcrumb showing
where you are. Long lists load in pages rather than stopping at an arbitrary
cut-off, so a 500-track queue is entirely reachable.
