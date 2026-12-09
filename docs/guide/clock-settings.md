# Clock settings: location and units

**Settings → Clock → Location & units** sets the time zone and the units for weather. By default both are Automatic, picked from the device's public IP address. A manual choice always wins.

## Controls

| Control | What it does |
|---|---|
| Look up location from IP | Master switch. On: the panel asks ip-api.com (plain HTTP) where its IP address is. Off: nothing is sent, and weather needs a manual city or coordinates. |
| Time zone | The first entry, **Automatic (from IP)**, follows the lookup. Any other entry is a manual zone and is kept until you pick Automatic again. |
| Units | **Automatic**, **Imperial** (°F, mph) or **Metric** (°C, km/h). Automatic uses Imperial in the United States and its territories, Liberia, the Bahamas, Belize, the Cayman Islands, Palau, Micronesia and the Marshall Islands. Everywhere else, including the UK and Canada, it uses Metric. |
| Status | The resolved zone, country, units and how long ago the last lookup ran. |
| Refresh now | Looks up the location again right away. Greyed out while the master switch is off. |

## When the lookup runs

- At start-up, then every 24 hours.
- When the panel's IP address or gateway changes.
- When you tap **Refresh now** or switch a setting back to Automatic.

If a lookup returns a different zone or country from the one in use, the panel waits for a second lookup about 10 minutes later and applies the change only if it matches. This stops a flapping answer from changing the clock. An unconfirmed answer is replaced after 7 days.

If a lookup fails, the last good value is kept and the panel retries after 5 minutes, doubling up to 60 minutes.

## 12-hour and 24-hour time

The first time a lookup succeeds on a panel that has no saved 12/24-hour choice, the panel sets 12-hour time for countries that commonly use it (for example the US, Canada, Australia, New Zealand and India) and 24-hour time elsewhere. After that, the **12-hour format** switch in **Settings → Clock → Display** is yours to change and is never overridden.

## Existing installs

A panel that already had a saved time zone or temperature unit keeps it: both are treated as manual choices after the update.

See [Privacy](https://github.com/nickbny/MusicHA-ESP32/blob/main/PRIVACY.md) for exactly what is sent.
