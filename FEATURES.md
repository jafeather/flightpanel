# Features

- **Nearby planes:** airline, aircraft, route, altitude, speed, direction and distance, as cards and a list, within a distance you set from your home location.
- **Always-tracked tail numbers:** up to eight private planes, shown wherever they are.
- **Followed flights:** a person's flight with their name, equipment, altitude, speed, direction and ETA, added by flight number.
- **Flighty calendar:** followed flights come from a Flighty calendar by themselves, through a small Google script ([`flighty/`](flighty/)) the panel reads every 10 minutes.
- **Airport weather:** when no planes are nearby, the nearest reporting airport's temperature, conditions, wind, visibility and ceiling, from the Aviation Weather Center. No account needed. A setting puts it in the regular rotation.
- **View timing:** how long each view stays up is set on the settings page.
- **Settings page:** protected by a password, along with Wi-Fi updates. An optional view shows its QR code on the panel.
- **Wi-Fi networks:** up to five, added on the settings page and tried from the top of the list down.
- **Color test:** labeled red, green and blue on the panel, to check the color order.

## Evaluated and skipped

- **Tailscale on the panel (December 2026):** remote access to the settings page through the unofficial add-on [esphome-tailscale](https://github.com/Csontikka/esphome-tailscale), looked at in v0.5.52. It is young and changes almost daily, mostly one person maintains it, no published professional security audit was found, the key is stored unencrypted on the panel, and a crash in it would restart the whole panel.
