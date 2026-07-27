# RP6502 Weather

Graphical US ZIP weather dashboard for the Picocomputer (**RP6502-RIA-W** + **RP6502-VGA**).

Enter a 5-digit ZIP → current conditions, 5-day forecast, and alerts. No API keys. Auto-refreshes every **3 minutes**.

## Hardware

| Piece | Role |
|-------|------|
| RP6502-RIA-W | Wi‑Fi + Hayes modem (`AT:`) for plain TCP |
| RP6502-VGA | Mode 1 text: 40×30 on 320×240 |
| Keyboard | Picocomputer HID and/or USB serial `TTY:` |

The RIA modem is **raw TCP only — no TLS**. Only plain **HTTP on port 80** works. The software emulator has no modem; run on real hardware with Wi‑Fi configured.

## Data sources (free HTTP)

| Service | URL host | Purpose |
|---------|----------|---------|
| [Zippopotam](http://api.zippopotam.us) | `api.zippopotam.us` | ZIP → city, state, lat, lon |
| [Open-Meteo](http://api.open-meteo.com) | `api.open-meteo.com` | Current + daily forecast (°F, humidity, wind, WMO codes) |
| [wttr.in](http://wttr.in) | `wttr.in` | Weather alerts when present |

Official NWS JSON is HTTPS-only, so alerts come from wttr.in when that feed has them; otherwise the UI shows “No active alerts.”

## Screen layout

1. **ZIP prompt** — type 5 digits, Enter to fetch  
2. **Dashboard**
   - Location (city, state, ZIP)
   - **NOW** — condition, temp °F, feels-like °F, humidity %, wind
   - **5-DAY FORECAST** — date, condition, high/low, precip %
   - **ALERTS** — up to 3 short lines
   - Status bar — auto-refresh countdown, Enter=ZIP, Esc=quit

## Controls

| Key | Action |
|-----|--------|
| **0–9** | Enter ZIP digits |
| **Backspace** | Delete last digit |
| **Enter** | Fetch weather / enter a new ZIP from the dashboard |
| **Esc** or **Q** | Quit |

## Build

Needs [cc65](https://cc65.github.io/) on your `PATH` (e.g. `~/.local/cc65/bin`).

```bash
cd client
cmake -S . -B build \
  -DCMAKE_TOOLCHAIN_FILE=tools/rp6502.cmake \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

Output: `client/build/weather.rp6502`

## Run on hardware

1. Configure Wi‑Fi on the RIA (`SET RF 1`, `SET SSID`, `SET PASS` as needed).
2. Load the ROM:
   - **USB mass storage:** `UPLOAD` / `run weather.rp6502`
   - **No USB drive** (`DIR`/`UPLOAD` → `?Not enabled`): BINARY-load into RAM, then `RESET` via `tools/rp6502.py`
3. Optional console on the host:

```bash
python3 tools/rp6502.py -d /dev/cu.usbmodemXXXX term
```

Example BINARY load (Python, from `client/`):

```python
from rp6502 import SerialDevice, Console, ROM
rom = ROM(); rom.add_rom_file('build/weather.rp6502')
d = SerialDevice('/dev/cu.usbmodem11201')  # your port
c = Console(d); c.send_break(); c.send_rom(rom); c.reset()
```

## Project layout

```text
client/
  src/main.c          Weather app (VGA + modem HTTP)
  tools/rp6502.py     Serial load / terminal helpers
  tools/rp6502.cmake  cc65 toolchain
  CMakeLists.txt      Target: weather → weather.rp6502
```

## Notes

- US ZIPs only (Zippopotam US path).
- Temperatures are Fahrenheit.
- One HTTP GET at a time over `AT:` — ZIP lookup, then forecast, then alerts.
- Quiet auto-refresh reuses the last ZIP without redrawing the entry screen.
