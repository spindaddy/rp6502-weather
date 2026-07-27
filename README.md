# RP6502 Weather

Graphical weather dashboard for the Picocomputer. Enter a US ZIP and see current conditions, a 5-day forecast, and alerts.

Requires **RP6502-RIA-W** (Wi‑Fi) + **RP6502-VGA**. Uses free plain-HTTP APIs (modem is TCP-only, no TLS):

| Service | Role |
|---------|------|
| [zippopotam.us](http://api.zippopotam.us) | ZIP → city / lat / lon |
| [Open-Meteo](http://api.open-meteo.com) | Current + daily forecast |
| [wttr.in](http://wttr.in) | Alerts when present |

## Build

From `client/` with the RP6502 cc65 kit:

```text
client/build/weather.rp6502
```

## Run

1. Wi‑Fi: `SET RF 1`, `SET SSID`, `SET PASS` as needed.
2. Load `weather.rp6502` on hardware (BINARY load if no USB drive).
3. On the VGA screen: type a 5-digit ZIP, **Enter** to fetch.
4. **Enter** again for another ZIP, **Esc** / **Q** to quit.

Keyboard works on the Picocomputer and via the USB serial `TTY:` console.
