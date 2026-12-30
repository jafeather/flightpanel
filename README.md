# Flight panel

Shows nearby planes, and private tail numbers you choose, on a 128x64 LED panel driven by a
Waveshare ESP32-S3 RGB matrix controller.

**Based on [Apollo Automation](https://apolloautomation.com)'s Apollo Pulse firmware.** The display's firmware is
a modified copy of their open-source [gameday-scoreboard](https://github.com/ApolloAutomation/gameday-scoreboard-main)
project, v2026.12.7. Most of the code here is their work. See [Credits](#credits).

| Folder | What it is |
|---|---|
| `esphome/` | The firmware on the panel, based on Apollo Pulse |
| `flighty/` | A small Google script that gives the panel the flights in a Flighty calendar |
| `wled/` | An earlier alternative that draws flights on a panel running WLED. Not in use |
| `previews/` | Pictures of the screens and the settings page |
| `FEATURES.md` | What the panel does |

The first commit is Apollo's firmware unchanged, so `git diff 3843565 -- esphome` shows everything
changed since. The scoreboard code has been taken out: no sports, weather or market sources, and no
requests to ESPN. A few leftovers are on purpose:

- `esphome/docs/`, Apollo's notes (`README.md`, `CLAUDE.md`, `AGENTS.md`, `ARCHITECTURE.md`), its release
  scripts and `esphome/.github/` are unchanged, and still describe the sports version. Nothing on the panel
  uses them.
- `espn` is still the name of the main C++ namespace. It's only a name.
- `gameday.yaml`, `gameday-2panel.yaml` and `gameday-scoreboard75.yaml` are Apollo's other boards. They pass
  ESPHome's config check but haven't been tried on hardware. This panel uses `gameday-waveshare.yaml`.
- Pulse Arcade's code is there but isn't compiled into this panel's build.

## Build and install

Needs Python 3 and ESPHome 2026.10.2. The settings page (user name `admin`) and updates over Wi-Fi share one
password: copy `esphome/firmware/secrets.yaml.example` to `secrets.yaml` beside it and set `panel_password`.
It's built in, so changing it means a new install.

```
cd esphome
python3 scripts/build_web.py      # after any change in firmware/web/
esphome compile firmware/gameday-waveshare.yaml
esphome upload firmware/gameday-waveshare.yaml --device <panel address>
```

The panel is `flightpanel-` plus the last six characters of its hardware address, so its settings page is at
`http://flightpanel-xxxxxx.local` as well as its IP address.

Settings, including the home location and Wi-Fi, stay on the panel through an install. Leave
"Install updates automatically" off on the settings page: Apollo's releases aren't made for this build.

Tests: `make` in `esphome/tests/` for the firmware (about two minutes), `npx playwright test` in
`esphome/tests/web/` for the settings page.

## Keep out of the repository

The Wi-Fi password, the panel password (`secrets.yaml`), home coordinates, WLED backups and startup logs.

## Credits

- **Firmware (`esphome/`):** based on Apollo Pulse by Apollo Automation, from
  [ApolloAutomation/gameday-scoreboard-main](https://github.com/ApolloAutomation/gameday-scoreboard-main).
  Copyright (c) 2026 Brandon Harvey and Apollo Automation, under the MIT License in
  [`esphome/LICENSE`](esphome/LICENSE). This project adds support for the Waveshare controller, takes out the
  scoreboard and adds to the flight tracker. It isn't made or supported by Apollo Automation.
- **WLED version (`wled/`):** based on [TheFlightWall_OSS](https://github.com/AxisNimble/TheFlightWall_OSS),
  under the Apache License 2.0 in [`wled/LICENSE`](wled/LICENSE).
