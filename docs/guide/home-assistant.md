# Home Assistant
The panel can appear in Home Assistant as an ESPHome device. With control turned on, Home Assistant can also start music, pick a room, pick a favorite and change volume. The connection uses the ESPHome native API on TCP port 6053.
::: warning Advisory information only
This page describes how the feature behaves. It is not a security assessment and not legal advice. The encryption code in this firmware was written for this project and has not been reviewed by an outside party. Use control only on a home network you trust.
:::
## Two levels
| Level | What Home Assistant gets | Connection |
|---|---|---|
| **Enable** | Read-only sensors: now playing, playing, current speaker, volume level, Wi-Fi signal, uptime, source, connection state | Unencrypted |
| **Allow Home Assistant control** | Everything above plus the Sonos media player, selects, volume numbers and buttons below | Encrypted with a key you copy to Home Assistant |
With control off, the panel behaves as a read-only device and ignores every command. With control on, a client that does not use the key is refused.
## Turn it on
1. On the panel, open **Settings → General → Home Assistant**.
2. Switch **Enable** on.
3. To allow control, switch **Allow Home Assistant control** on. The panel creates a random 32-byte key the first time.
4. Switch **Show** next to **Encryption key** to read the key. It is a 44-character string. The panel hides it again after 30 seconds and when you leave the page.
5. Optional: switch **Allow restart from HA** on to list a Restart button. It is off by default.
6. Optional: **Debug information** adds memory, task stack, restart history and speaker sync readings.
The **Status** and **Address** rows show whether the panel is listening and the address to use.
## Add the panel in Home Assistant
1. In Home Assistant open **Settings → Devices and services**. The panel is normally found on its own through mDNS as `sonosesp-<last 6 characters of the MAC>`.
2. If it is not found, choose **Add integration**, pick **ESPHome**, enter the panel's IP address as the host and `6053` as the port.
3. When Home Assistant asks for an encryption key, paste the key from the panel.
If Home Assistant says the key is invalid, the pasted key differs from the one on the panel. If it asks for a key you did not expect, control is on and the panel refused the unencrypted connection.
## Entities
Names are what Home Assistant shows. Entity ids are chosen by Home Assistant.
| Entity | Type | What it does |
|---|---|---|
| **Now playing**, **Playing**, **Current speaker**, **Volume level**, **WiFi signal**, **Uptime** | sensors | Read-only values |
| **Source** | text sensor | Spotify, Radio, Line-in, TV, Plex, Queue, Idle or Other |
| **Connection state** | text sensor | OK, Slow, Reconnecting or Lost, from the panel's link to the speaker |
| **Sonos** | media player | Play, pause, stop, toggle, mute, unmute, volume up and down, volume set, play media URL |
| **Speaker** | select | Chooses the room the panel controls. Options are the rooms the panel has discovered |
| **Favorite** | select | Plays a favorite, the same way a tap on the panel does, including the 20 second check and revert. Shows the favorite that is playing, or unavailable |
| **Recent** | select | Replays a recent item. Plex plays appear here |
| **Volume** | number, 0 to 100 | Group volume of the selected room |
| **Room volume 1** to **Room volume 8** | numbers, 0 to 100 | Volume of one member of the selected group |
| **Room 1** to **Room 8** | text sensors | The room name that belongs to each slot |
| **Play**, **Pause**, **Next**, **Previous** | buttons | Transport controls |
| **Restart panel** | button | Restarts the panel. Listed only with **Allow restart from HA** |
### Fixed room slots
The room slots are named by position, not by room. Slot 1 is the group coordinator and the others follow in the order the panel lists the group members. **Room 1** to **Room 8** carry the room name for each slot, and a slot with no room reports unavailable and ignores commands. A group of more than eight members shows the first eight. Slots are fixed so that grouping changes do not disconnect Home Assistant.
### Select lists
The **Speaker**, **Favorite** and **Recent** option lists are fixed for each connection. When a list changes and stays changed for 5 seconds, the panel closes the connection so Home Assistant lists the entities again. This happens at most once a minute, and Home Assistant shows the entities as unavailable for a few seconds. Option names are cut at 40 bytes, duplicates get a number such as `(2)`, and an empty list shows the single option `None`.
## Behavior to know
- **Stop is pause.** The panel has no stop action, so the media player's stop command pauses.
- **No next or previous on the media player.** The ESPHome media player has no command for them. Use the **Next** and **Previous** buttons.
- **No track details on the media player.** The protocol has no title, artist or album field. Use the **Now playing** sensor.
- **Panel touch wins.** Volume, room and music selections from Home Assistant are dropped for 1.5 seconds after a touch on the panel.
- **Old commands are dropped.** A command that waits more than 3 seconds on the panel is discarded.
- **Link down.** Commands that need the speaker are refused while the panel shows no connection to it, and the media player shows Off.
- **Rate limit.** Each connection may send a burst of 10 commands, then 5 per second. Extra commands are dropped and counted. With **Debug information** on, **HA commands dropped** and **HA last drop reason** show the count and the reason.
- **Announcements, enqueue, repeat and turn on or off** are refused.
## Play a media URL
The media player accepts a URL to play. The panel passes it to the selected group; it does not fetch the URL itself.
- Use an `http://` or `https://` address, for example `http://192.168.1.20:8123/local/chime.mp3`. Use the Home Assistant host's LAN IP address, because the speaker must be able to reach the address.
- The panel refuses a URL that is empty, longer than 512 bytes, contains a control character or a user name and password (`user@host`), or points at `localhost`, `127.x`, `0.0.0.0`, `::1` or a link-local `169.254.x` address.
- Whether a Sonos speaker accepts a given Home Assistant media URL, such as `https`, text-to-speech proxy paths or a particular audio type, has not been verified on hardware. If nothing plays, the panel's play button shows a failure after about 12 seconds.
## Restart from Home Assistant
**Restart panel** exists only when both **Allow Home Assistant control** and **Allow restart from HA** are on. Anyone with the key can then restart the panel. Switch it off if you do not need it.
## Replace the key
**Generate new key** replaces the key. The panel asks for a second tap within 4 seconds to confirm, closes the Home Assistant connection, and Home Assistant must be given the new key before it can reconnect. Do this if the key was shared by mistake.
## Limits
- The key is stored unencrypted in the panel's flash. Someone who can read the flash chip can read the key.
- Anyone on your network can open port 6053 and try handshakes. The panel spaces handshake attempts 2 seconds apart and refuses new connections for 60 seconds after 5 failures in 60 seconds. This bounds the effort, and it does not make the key guessable or unguessable by itself. The key is 256 bits of random data.
- Anyone who has the key can control the speakers. The encryption protects the traffic from other devices on the network, and it does not protect against a person who holds the key.
- The panel serves one Home Assistant connection at a time.
- The encryption (Noise_NNpsk0_25519_ChaChaPoly_SHA256) is implemented in this project's own code and has not been reviewed by an outside party. It passes published test vectors and a cross-check against other implementations in this repository's tests, and that is not a substitute for review.
## Not verified on hardware
These were tested only against a host build with a simulated Sonos and the aioesphomeapi client. They are not confirmed on a panel:
- Time the Noise handshake takes on the ESP32-P4 (the panel logs `[HA] noise handshake ms=` on the first connection).
- Memory use of the Home Assistant task while a client is connected, and its effect on album art downloads.
- A Sonos speaker fetching a media URL served by Home Assistant.
- The full flow with a real Home Assistant installation, including entity discovery and the relist after a select list changes.
- Muted state for a multi-speaker group. The reading comes from the selected speaker and may differ from the group mute.
- The panel's behavior when its Wi-Fi drops while a Home Assistant client is connected.
