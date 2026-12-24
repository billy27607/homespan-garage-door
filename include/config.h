#pragma once

// Passwords live in secrets.h, which is gitignored.
// First build: cp include/secrets.example.h include/secrets.h  and edit it.
#if __has_include("secrets.h")
#include "secrets.h"
#else
#error "include/secrets.h not found: copy include/secrets.example.h to include/secrets.h and set your passwords"
#endif

// ---- Firmware ----------------------------------------------------------------
#define FW_VERSION "0.1.0"

// ---- Network name -----------------------------------------------------------
// mDNS hostname is HOSTNAME_BASE-<12-digit MAC>.local, e.g. garage-a1b2c3d4e5f6.local
#define HOSTNAME_BASE "garage"

// ---- Setup access point / captive portal ------------------------------------
// Join this network from a phone to configure Wi-Fi (password: AP_PASSWORD in secrets.h).
#define AP_SSID "Garage-Setup"

// Captive portal gives up and reboots after this long without a save. Only applies
// when Wi-Fi is already saved; otherwise it stays up until it is used.
#define AP_TIMEOUT_MS (5UL * 60UL * 1000UL)

// ---- Dashboard --------------------------------------------------------------
// HomeSpan's HomeKit server owns port 80, so the dashboard lives on its own port.
#define DASHBOARD_PORT 8080
#define DASHBOARD_USER "admin" // password: DASHBOARD_PASSWORD in secrets.h
// How often the dashboard refreshes.
#define DASHBOARD_POLL_MS 2000

// ---- Door hardware ----------------------------------------------------------
// GPIO numbers for the ESP32-C6 Super Mini.
#define RELAY_PIN 20         // relay wired across the opener's wall-button terminals
#define RELAY_ACTIVE_HIGH 1  // 1 if the relay closes when the pin is HIGH, 0 for active-low boards
#define CLOSED_SENSOR_PIN 18 // contact that closes (to GND) when the door is fully closed
#define OPEN_SENSOR_PIN 19   // contact that closes (to GND) when the door is fully open; -1 if not fitted
#define STATUS_PIXEL_PIN 8   // on-board WS2812 RGB LED, used as HomeSpan's status light
#define CONTROL_PIN 9        // HomeSpan control button (the BOOT button on the Super Mini)

// A reed switch must read the same for this long before a change counts.
#define SENSOR_DEBOUNCE_MS 100

// Defaults for the settings editable on the dashboard (stored in NVS).
#define DEFAULT_TRAVEL_SEC 15 // time the door takes to fully open or close
#define DEFAULT_PULSE_MS 500  // how long the relay "presses" the button

// After a press, if the closed sensor hasn't changed within this long, the
// door is reported as not responding (see README).
#define START_TIMEOUT_MS 5000
// Minimum gap between two relay presses, so the opener never sees a double press.
#define MIN_PRESS_GAP_MS 1500
