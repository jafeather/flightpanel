# Test fixtures

Flight Tracker, recorded 2026-11-12 around 04:00 UTC with a `curl/8.0`
User-Agent, around JFK (40.64, -73.78) and O'Hare (41.98, -87.90). Each
file is the whole answer as sent:

| File | Source |
| --- | --- |
| `flights_adsbfi_jfk.json` | `opendata.adsb.fi/api/v3/lat/40.64/lon/-73.78/dist/25`: 57 aircraft, 34 of them on the ground (`"alt_baro":"ground"`), callsigns like `00000000` and `.N950JT` (29,321 bytes) |
| `flights_adsblol_jfk.json` | `api.adsb.lol/v2/point/40.64/-73.78/25`, seconds later: the same shape, no `desc`, `ownOp` or `year` (25,284 bytes) |
| `flights_readsb_ord.json` | `opendata.adsb.fi/api/v2/lat/41.98/lon/-87.90/dist/10`: readsb's own API shape (`now` first, then `aircraft`, `resultCount`), as a receiver's `?circle=` answers (12,916 bytes) |
| `flights_adsbfi_empty.json` | `opendata.adsb.fi/api/v3/lat/0/lon/-140/dist/10`: open ocean, `"ac":[]` |
| `flights_routeset_jfk.json` | `POST http://adsb.im/api/0/routeset` for eight callsigns from the JFK read: plausible and implausible routes and one unknown (5,569 bytes) |
| `flights_routeset_unknown.json` | The same for two unknown callsigns, NetJets (answered `null`), and two airline flights |
| `flights_routeset_legs.json` | UAL755's four-stop route (RNO-SFO-IAD-BOS), DAL2064 and FIN16 |
| `flights_routeset_far.json` | Positions far from the routes: `plausible` false |
| `flights_adsbdb_ual755.json`, `flights_adsbdb_jbu1407.json` | `api.adsbdb.com/v0/callsign/<callsign>`: one origin and destination, no plausible flag |
| `flights_adsbdb_aal1070.json` | adsbdb's route for AAL1070 is DFW-TPA while the plane was over New York (adsb.im had CLT-LGA) |
| `flights_adsbdb_unknown.json` | adsbdb's 404 body for an unknown callsign |
| `flights_fr24_nyc.json` | `data-cloud.flightradar24.com/zones/fcgi/feed.js?bounds=41.2,40.2,-74.6,-73.5&...&gnd=0&air=1&stats=0` around New York, 2026-11-12: `full_count`, `version`, then 34 flights, each an array (hex, lat, lon, track, altitude, speed, squawk, radar, type, registration, timestamp, origin, destination, flight number, on ground, vertical speed, callsign, a flag, airline). Some have one end of their route or none (4,502 bytes) |

tar1090's and PiAware's `aircraft.json` have readsb's shape without `dst`,
`dir`, `t` and `r`; `test_flights.cpp` strips those from
`flights_readsb_ord.json` rather than keeping a separate file. adsb.im's
routeset answers 403 over https unless approved; over plain http it
answered these.

`land_versailles.bin` is the landmark set the settings page builds for
38.05, -84.73; `UPDATE_LAND_FIXTURE=1` in `tests/web` writes it again.

`set_cases.json` holds the settings page's set requests, read by both
`test_set.cpp` and `web/mock_device.py`.

`flights_metar_made_up.json` is not recorded: one invented airport report in
the Aviation Weather Center's format, a seed for the fuzzer.
