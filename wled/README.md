# FlightWall for WLED

Shows nearby flights on a 128x64 WLED matrix. WLED stays on the display; this program draws the
screens and sends them over the network (DDP, UDP port 4048). When it stops, WLED goes back to its own effect.

1. Copy `config.example.json` to `config.json` and set `latitude` and `longitude`.
2. Try it: `python3 flightwall.py --demo` shows sample flights, `python3 flightwall.py` shows live ones.
3. Keep it running on an always-on machine: `docker compose up -d --build`.

| Setting | Meaning |
|---|---|
| `radius_miles`, `min_altitude_ft`, `max_flights` | Which flights to show, nearest first |
| `seconds_per_flight` | How long each flight stays up |
| `adsb_url` | Your own receiver's `aircraft.json`, or `null` for adsb.lol |
| `when_idle` | `clock`, or `wled` to let WLED show its own effect when nothing is nearby |

Positions come from adsb.lol, airlines and routes from adsbdb.com. Neither needs a key. Both see the
requests: adsb.lol gets your latitude and longitude to four decimals.

Based on [TheFlightWall_OSS](https://github.com/AxisNimble/TheFlightWall_OSS) (Apache-2.0, see `LICENSE`).
Rewritten in Python, with the LED driver and data sources replaced. Fonts are from the Adafruit GFX Library (BSD, see `LICENSE-fonts`).
