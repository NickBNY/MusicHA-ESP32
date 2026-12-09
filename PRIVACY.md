# Privacy

SonosESP runs on your own network and talks to your own speakers. This page
covers the one thing it sends anywhere else, and what it deliberately does not.

## The panel count

Once per startup, about ninety seconds in, the panel makes a single request:

```
GET https://pizza.goatcounter.com/count?p=/boot/2.1.2/4in
User-Agent: SonosESP/2.1.2 (esp32-p4)
```

That is the whole thing. **Two facts: which firmware version it is running, and
whether it is a 4-inch or 7-inch panel.** It exists so the project can answer
"how many of these are actually out there" — download counts show how many
people fetched a file, not how many panels are switched on.

### What is never sent

- **No MAC address, serial number, or device ID.** Nothing that identifies your
  particular panel, now or across reboots.
- **No location in the panel count.** The request above carries no coordinates,
  no postcode and no Wi-Fi survey. The analytics service records the country it
  arrived from, derived from the IP address at its end and then discarded.
  (The panel separately looks up an approximate location —
  see [Location lookup](#location-lookup-time-zone-units-weather)
  below.)
- **No IP address is stored.** GoatCounter uses it to work out the country and
  does not keep it.
- **Nothing about your music.** No room names, no speaker names, no track,
  artist, album, playlist or queue. No Wi-Fi network name. No Sonos account
  information — the firmware never has any.
- **No cookies, no advertising, no third-party trackers.**

### Turning it off

**Settings → General → Anonymous stats → "Count this panel"**

It is on by default and the switch is remembered across reboots and updates.
When it is off the panel makes no request at all — nothing is queued, retried or
sent later.

If you would rather it never be compiled in, build with `-DANALYTICS_ENABLED=0`.

### Who can see the results

The aggregate numbers are published on the
[project homepage](https://nickbny.github.io/MusicHA-ESP32/) — a total, a country
breakdown and a firmware-version split. That is the same data you would see; it
is not shared with anyone else, sold, or used for advertising.

## Location lookup (time zone, units, weather)

The panel can work out its time zone and whether to show Imperial or Metric units
from its public IP address. The weather widget uses the same lookup when its
location is set to **Auto-detect**. This is on by default.

The panel asks a third-party service, ip-api.com, to guess where it is:

```
GET http://ip-api.com/json?fields=status,lat,lon,city,timezone,countryCode,offset
```

What to know about it:

- **ip-api.com sees your public IP address.** That is how the service works. The
  request contains nothing else: no device identifier, no account, no Wi-Fi
  details.
- **It is plain HTTP, not HTTPS.** The reply (approximate latitude, longitude,
  city, time zone name and country) comes back unencrypted and is readable by
  anything on the path.
- **It is a city-level guess, not your address.** IP geolocation typically
  resolves to a town or an ISP's regional hub, and is often wrong by miles.
- **When it runs:** at start-up, about every 24 hours, when the panel's network
  address changes, and when you tap **Refresh now**. A changed answer is checked
  a second time before it is used.
- **Where the result goes:** the panel keeps the zone name, country and city on
  the device. For weather, the coordinates are sent to Open-Meteo (over HTTPS) to
  get the forecast. Nothing is sent to us.

**To stop it:** turn off **Look up location from IP** in **Settings → Clock →
Location & units**. The panel then never contacts ip-api.com. Choose a manual time
zone and manual units there as well, and give weather a city or your own
coordinates in **Settings → Clock → Weather**. Picking a manual zone and manual
units alone also stops the lookups for them, but weather on Auto-detect still
uses the lookup until you choose a city or coordinates.

## Plex

Plex is off by default. If you turn it on, the panel stores the server address
and an optional Plex token on the device, unencrypted, the same way it stores
your Wi-Fi password. Both are sent only to the server you entered, on your own
network, over plain HTTP. The token is also embedded in the track and artwork
addresses that are placed in your speakers' queue, so your speakers hold a copy.
Nothing goes to Plex's cloud services or to this project, and the anonymous
panel count described above is unchanged.

## Everything else the panel talks to

All of these are direct requests from the panel, on your own initiative, and
none of them involve us:

| Service | Why | When |
|---|---|---|
| Your Sonos speakers | The entire point of the device | Continuously, on your LAN |
| LRCLIB | Synced lyrics | When a track changes, if lyrics are enabled |
| Open-Meteo | Weather on the clock screensaver | Periodically, if the widget is on |
| ip-api.com | Approximate location, time zone and country from your IP, for automatic time zone, units and weather. **Plain HTTP** | At start-up, about every 24 hours, on network change and on Refresh now; off with the **Look up location from IP** switch |
| Bing | Daily wallpaper photos for the clock screensaver background | On entry and every few minutes, if photo backgrounds are on |
| Album art hosts | Cover images, at whatever URL Sonos supplies | Per track |
| GitHub | Checking for and downloading firmware updates | On an update check, and once a day in the background |

Your Wi-Fi credentials are stored on the device and are never transmitted
anywhere. See [SECURITY.md](.github/SECURITY.md) for how they are stored and
what that means if you pass the hardware on.

## Questions

Open an issue. If something here is unclear or looks wrong, that is worth
fixing — say so.
