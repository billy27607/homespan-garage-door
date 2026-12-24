# HomeSpan Garage Door

ESP32-C6 HomeKit garage door opener firmware built with HomeSpan and PlatformIO.

## Overview

- HomeKit control via HomeSpan (`GarageDoorOpener` service: current/target door state, obstruction)
- Relay "presses" the opener's wall button (momentary pulse)
- Closed and open position contacts, debounced. Doors moved by a remote or the wall button are tracked too.
- Obstruction alert when the door doesn't respond, stops partway, or reverses while closing
- Password-protected web dashboard (door status, open/close, timing settings, HomeKit pairing reset, factory reset)
- Captive-portal Wi-Fi setup (also sets the dashboard password and HomeKit setup code)
- OTA firmware updates (ESP OTA)

## Hardware

Board: **ESP32-C6 Super Mini** (4 MB flash, native USB). Pins are set in `include/config.h`:

| Function | GPIO | Notes |
|---|---|---|
| Door relay | 20 | `RELAY_ACTIVE_HIGH` = 1; set 0 for an active-low relay module |
| Closed contact | 18 | Closes to GND when the door is fully closed (internal pull-up) |
| Open contact | 19 | Closes to GND when the door is fully open. Set `OPEN_SENSOR_PIN` to -1 if not fitted |
| Status LED | 8 | On-board WS2812 RGB pixel (HomeSpan status) |
| Control button | 9 | On-board BOOT button (HomeSpan control button) |

Wire the relay's normally-open contacts across the opener's wall-button terminals. Reed switches or dry relay contacts both work for the position inputs.

GPIO8 and GPIO9 are strapping pins. Don't hold the BOOT button while powering up unless you want download mode.

## First-time setup

1. Install PlatformIO in VS Code and open this folder.
2. Create the gitignored secrets files from the templates and set your passwords:
   ```sh
   cp include/secrets.example.h include/secrets.h   # AP_PASSWORD, DASHBOARD_PASSWORD, OTA_PASSWORD
   cp secrets.example.ini secrets.ini               # OTA upload password (must match OTA_PASSWORD)
   ```
   The build stops with an error until `include/secrets.h` exists.
3. Flash over USB: `pio run -t upload`, then `pio device monitor`.
4. Later updates over the network: set `upload_port` in the `[env:ota]` section of `platformio.ini` to `garage-<mac>.local` (printed on the serial log) or the IP, then `pio run -e ota -t upload`.

## Door logic

- A request from HomeKit, the dashboard or serial presses the relay once. Presses are at least 1.5 s apart (`MIN_PRESS_GAP_MS`).
- A request made while the door is moving is queued and carried out when the door stops. The firmware never sends a press mid-travel, because what a press does then (stop or reverse) depends on the opener.
- **Open**: complete when the open contact closes. With no open contact, the door counts as open once the travel time has passed after it leaves the closed contact.
- **Close**: complete when the closed contact closes.
- **Obstruction** is reported (and the door state corrected) when:
  - the door doesn't leave its start contact within 5 s of a press (`START_TIMEOUT_MS`),
  - it hasn't arrived after 1.5 × the travel time, or
  - it returns to fully open while closing (safety reversal).
  It clears on the next move or when the door reaches a resting position.
- Movement started by a remote or the wall button is picked up from the contacts. Without an open contact, closing from open is only seen when the door reaches closed.

Travel time (default 15 s) and relay press length (default 500 ms) are set on the dashboard and stored in NVS.

Serial commands (HomeSpan): `s` status, `r` toggle sensor reporting, `o` open, `c` close.

## Web interface

### Wi-Fi setup (captive portal)
The device starts its own access point, **`Garage-Setup`** (password: `AP_PASSWORD`), when:
- it boots with no Wi-Fi saved (first use, or after a factory reset),
- you pick **Launch Access Point** with the control button: hold BOOT about 3 s until the status LED changes (command mode), press it briefly to step to mode 3 (three blinks), then hold it about 3 s and let go to select. The LED flashes rapidly for a few seconds while it scans, then turns solid blue when the network is up,
- you press **Change Wi-Fi network** on the dashboard, or
- you type `A` on the serial console.

With no Wi-Fi saved you can also type `W` on the serial console to enter credentials there.

Join it from a phone and the setup page pops up (or browse to `http://192.168.4.1/`). Choose a network, enter its password, and optionally set the dashboard **admin password** (8+ characters) and the **HomeKit setup code** (default `466-37-726`). The device saves and restarts. If Wi-Fi was already saved, it restarts anyway after 5 minutes without a save; otherwise setup stays up until it is used. The door can't be controlled while the portal is up.

### Dashboard
Browse to `http://garage-<mac>.local:8080/` or `http://<device-ip>:8080/` and log in as `admin`. It refreshes every 2 seconds and shows:
- door state, target, open/closed contact states, last event and relay press count, with **Open** / **Close** buttons
- door timing (travel time and relay press length)
- Wi-Fi, IP, uptime, free memory, firmware version
- HomeKit pairing status with **Reset HomeKit pairing**
- **Factory reset**: erases Wi-Fi, HomeKit pairing and setup code and the admin password, but keeps the door timing. The device gets a new HomeKit ID.

Endpoints (all require basic auth):
- `GET /` dashboard, `GET /api/status` JSON status
- `POST /api/door?target=open|close`
- `POST /api/settings?travel=<s>&pulse=<ms>`
- `POST /api/wifi-setup`, `POST /api/homekit-unpair`, `POST /api/factory-reset`

## Notes

- The dashboard uses HTTP basic auth over plain HTTP, so keep it on a trusted LAN. Anyone with the admin password can open the door.
