#pragma once

#include <Arduino.h>

// Web interface for the garage door opener:
//   - Captive-portal Wi-Fi setup served from an internal access point
//     (replaces HomeSpan's built-in AP via homeSpan.setApFunction()).
//   - Password-protected dashboard on DASHBOARD_PORT with live door status,
//     open/close buttons, door timing settings, HomeKit pairing reset,
//     factory reset, and a button to re-enter Wi-Fi setup.

// Call in setup() BEFORE homeSpan.begin().
void webPortalInit();

// Call from loop() after homeSpan.poll().
void webPortalLoop();

// ---- Device hooks, implemented in main.cpp ----------------------------------

// Device fields for /api/status, as JSON object members without the braces.
String deviceStatusJson();

// Asks the door to open (true) or close (false), the same as from the Home app.
bool deviceCommand(bool open, String &msg);

// Validates and stores the door travel time (seconds) and relay press length (ms).
bool deviceSetSettings(int travelSec, int pulseMs, String &msg);

// Releases the relay. Called before the blocking setup portal starts,
// because the door's control loop doesn't run while it is up.
void deviceSafeStop();

// Turns the status LED solid blue: the setup network is up and can be joined.
void deviceShowPortalReady();

// Erases all NVS (Wi-Fi, HomeKit pairing and setup code, dashboard password)
// except the door settings, then restarts.
void deviceFactoryReset();
