# HomeSpan Garage Door Controller

An ESP32-based HomeKit garage door opener controller built with the [HomeSpan](https://github.com/HomeSpan/HomeSpan) library. Connects a Wemos D1 Mini32 to a garage door relay and two magnetic contact sensors, exposing the door as a native HomeKit accessory controllable from the Home app, Siri, and automations.

## Features

- Open and close the garage door from HomeKit
- Real-time door state: open, closed, opening, closing, or stopped
- Obstruction detection — flags the door as stopped if it doesn't reach a sensor within 20 seconds
- External movement detection — syncs HomeKit state when the door is operated by a wall button or remote
- Over-the-Air (OTA) firmware updates over WiFi
- Supports four hardware unit variants (`bw0030`–`bw0033`) via swappable config headers

## Hardware

| Component | Description |
|---|---|
| MCU | Wemos D1 Mini32 (ESP32, 240 MHz) |
| Relay | Dry-contact relay wired in parallel with the wall button |
| Open sensor | Magnetic reed switch at the fully-open position |
| Closed sensor | Magnetic reed switch at the fully-closed position |

### Pin Assignments

| Unit | Control | Status LED | Trigger | Open Sensor | Closed Sensor | Trigger Logic |
|---|---|---|---|---|---|---|
| bw0030 | 23 | 2 | 26 | 18 | 19 | Active LOW |
| bw0031 | 23 | 2 | 26 | 18 | 19 | Active LOW |
| bw0032 | 23 | 2 | 26 | 18 | 19 | Active HIGH |
| bw0033 | 9 | 10 | 8 | 6 | 7 | Active LOW |

**Contact sensors** are wired to GPIO with `INPUT_PULLUP`; the sensor reads `true` (active) when the pin is pulled LOW (closed circuit).

## Software Dependencies

| Dependency | Version |
|---|---|
| [HomeSpan](https://github.com/HomeSpan/HomeSpan) | ^2.1.7 |
| PlatformIO / Espressif32 | 55.03.37 |
| Arduino framework | — |

## Project Structure

```
.
├── platformio.ini          # PlatformIO build & upload configuration
├── src/
│   ├── main.cpp            # Application logic — DEV_Identify and DEV_GarageDoor services
│   ├── bw0030.h            # Unit bw0030 pin/pairing config
│   ├── bw0031.h            # Unit bw0031 pin/pairing config
│   ├── bw0032.h            # Unit bw0032 pin/pairing config (inverted trigger)
│   └── bw0033.h            # Unit bw0033 pin/pairing config (alternate pins)
├── include/                # Project-level headers (see include/README)
├── lib/                    # Local libraries (see lib/README)
└── test/                   # Unit tests (see test/README)
```

## Building and Flashing

### Prerequisites

- [PlatformIO](https://platformio.org/) (VS Code extension or CLI)
- ESP32 target on the same WiFi network as your development machine (for OTA)

### Select the target unit

In `src/main.cpp`, line 2, change the `#include` to match the unit you are building:

```cpp
#include "bw0030.h"   // or bw0031.h / bw0032.h / bw0033.h
```

### First flash (USB)

Connect the ESP32 via USB and run:

```bash
pio run --target upload
```

> Remove or comment out `upload_protocol`, `upload_port`, and `upload_flags` in `platformio.ini` to revert to serial upload.

### Subsequent flashes (OTA)

Once the device is running and on the network, upload over WiFi:

```bash
pio run --target upload
```

The default OTA target IP is `192.168.100.66` with password `homespan-ota` (see `platformio.ini`).

## HomeKit Pairing

After first boot, pair the accessory in the Home app:

1. Open the **Home** app → tap **+** → **Add Accessory**
2. Choose **More options** if the device is not auto-discovered
3. Enter the 8-digit pairing code for the unit:

| Unit | Pairing Code |
|---|---|
| bw0030 | `14040030` |
| bw0031 | `14040031` |
| bw0032 | `14040032` |
| bw0033 | `14040033` |

The Control Pin (GPIO 23 on most units) can also be held during boot to enter HomeSpan's command mode for re-pairing or WiFi reconfiguration.

## State Machine

The `DEV_GarageDoor::loop()` method runs on every HomeSpan poll cycle and maintains door state:

```
HomeKit command
      │
      ▼
  trigger()  ──── 250 ms pulse on TRIGGER_PIN
      │
      ▼
current = opening (2) or closing (3)
      │
      ├─ sensor reached within 20 s ──► current = open (0) or closed (1)
      │
      └─ timeout (20 s, no sensor) ───► current = stopped (4), obstruction = true
```

External movement (wall button / remote) is detected when sensors change without a HomeKit command having been issued; the target and current states are updated accordingly to stay in sync.

## Serial Debugging

Connect at **115200 baud**. The firmware logs state transitions at LOG1 level:

```
Configuring Garage Door Opener
Opening Garage Door
door is open
Closing Garage Door
door is closed
Door is stopped        ← obstruction detected
returned to closed     ← recovered from stopped state
```

Increase HomeSpan's log level in `setup()` with `homeSpan.setLogLevel(1)` if log output is not visible.

## License

This project is personal/private firmware by Billy Willis. No license is granted for redistribution.
