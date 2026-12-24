#include "HomeSpan.h"
#include <Preferences.h>
#include <esp_mac.h>
#include <nvs_flash.h>
#include "config.h"
#include "WebPortal.h"

// How it works
// ------------
// The relay is wired in parallel with the opener's wall button, so a "press"
// does whatever the button does (open, close, or stop). A reed switch tells us
// when the door is fully closed, and an optional second one when it is fully
// open. Without the open switch, the door counts as open once the travel time
// has passed after it leaves the closed switch.
//
// Movement from the wall button or a remote is picked up from the switches, so
// HomeKit always follows the real door.

#define PREFS_NAMESPACE "garage"
#define PREFS_TRAVEL "travelSec"
#define PREFS_PULSE "pulseMs"

const int minTravelSec = 3, maxTravelSec = 120;
const int minPulseMs = 100, maxPulseMs = 3000;

bool reporting = false; // serial 'r': log every state change in detail

static const char *stateName(int s)
{
    static const char *names[] = {"Open", "Closed", "Opening", "Closing", "Stopped"};
    return (s >= 0 && s <= 4) ? names[s] : "?";
}

////////////////////////////////////
//   REED SWITCH WITH DEBOUNCE    //
////////////////////////////////////

struct ReedSwitch
{
    int pin;
    bool active = false; // debounced: true when the magnet is at the switch
    bool lastRaw = false;
    uint32_t rawChangedAt = 0;

    explicit ReedSwitch(int p) : pin(p) {}

    bool fitted() const { return pin >= 0; }

    void begin()
    {
        if (!fitted())
            return;
        pinMode(pin, INPUT_PULLUP);
        lastRaw = active = digitalRead(pin) == LOW; // switch closes to GND
        rawChangedAt = millis();
    }

    // Returns true when the debounced state changes.
    bool poll()
    {
        if (!fitted())
            return false;
        bool raw = digitalRead(pin) == LOW;
        uint32_t now = millis();
        if (raw != lastRaw)
        {
            lastRaw = raw;
            rawChangedAt = now;
        }
        if (raw != active && now - rawChangedAt >= SENSOR_DEBOUNCE_MS)
        {
            active = raw;
            return true;
        }
        return false;
    }
};

////////////////////////////////////
//   GARAGE DOOR SERVICE          //
////////////////////////////////////

struct DEV_GarageDoor;
DEV_GarageDoor *doorRef = nullptr;

struct DEV_GarageDoor : Service::GarageDoorOpener
{
    // Not saved in NVS: the switches give the real state at boot.
    Characteristic::CurrentDoorState current{Characteristic::CurrentDoorState::CLOSED};
    Characteristic::TargetDoorState target{Characteristic::TargetDoorState::CLOSED};
    Characteristic::ObstructionDetected obstruction{Characteristic::ObstructionDetected::NOT_DETECTED};

    enum Position { POS_CLOSED, POS_OPEN, POS_BETWEEN };

    ReedSwitch closedSw{CLOSED_SENSOR_PIN};
    ReedSwitch openSw{OPEN_SENSOR_PIN};

    Preferences prefs;
    int travelSec = DEFAULT_TRAVEL_SEC;
    int pulseMs = DEFAULT_PULSE_MS;

    // Relay
    bool relayOn = false;
    uint32_t pressAt = 0;
    uint32_t pressCount = 0; // since boot

    // Movement
    bool moving = false;
    int moveTarget = 0;     // TargetDoorState value the door is heading to
    bool commanded = false; // we pressed the button (vs. a remote / wall button)
    bool leftStart = false; // the door has left the switch it started at
    uint32_t moveStart = 0;

    // A HomeKit or dashboard request that is waiting to be carried out
    bool commandPending = false;
    int pendingTarget = 0;

    String lastEvent = "Started";
    uint32_t lastEventAt = 0;

    DEV_GarageDoor() : Service::GarageDoorOpener()
    {
        prefs.begin(PREFS_NAMESPACE, false);
        travelSec = constrain(prefs.getInt(PREFS_TRAVEL, DEFAULT_TRAVEL_SEC), minTravelSec, maxTravelSec);
        pulseMs = constrain(prefs.getInt(PREFS_PULSE, DEFAULT_PULSE_MS), minPulseMs, maxPulseMs);

        pinMode(RELAY_PIN, OUTPUT);
        setRelay(false);
        closedSw.begin();
        openSw.begin();

        // Start from what the switches say.
        switch (position())
        {
        case POS_CLOSED:
            setStates(Characteristic::CurrentDoorState::CLOSED, Characteristic::TargetDoorState::CLOSED);
            break;
        case POS_OPEN:
            setStates(Characteristic::CurrentDoorState::OPEN, Characteristic::TargetDoorState::OPEN);
            break;
        default:
            // Without an open switch, "not closed" is the best we know: open.
            setStates(openSw.fitted() ? Characteristic::CurrentDoorState::STOPPED : Characteristic::CurrentDoorState::OPEN,
                      Characteristic::TargetDoorState::OPEN);
        }
        logEvent(String("Boot: door ") + stateName(current.getVal()));
    }

    Position position() const
    {
        if (closedSw.active)
            return POS_CLOSED;
        if (openSw.fitted() && openSw.active)
            return POS_OPEN;
        return POS_BETWEEN;
    }

    void setRelay(bool on)
    {
        relayOn = on;
        digitalWrite(RELAY_PIN, on == (RELAY_ACTIVE_HIGH != 0) ? HIGH : LOW);
    }

    void press()
    {
        setRelay(true);
        pressAt = millis();
        pressCount++;
        LOG1("Relay press (%d ms)\n", pulseMs);
    }

    void setStates(int cur, int tgt)
    {
        if (current.getVal() != cur)
            current.setVal(cur);
        if (target.getVal() != tgt)
            target.setVal(tgt);
    }

    void setObstruction(bool on)
    {
        if (obstruction.getVal() != (int)on)
            obstruction.setVal(on);
    }

    void logEvent(const String &e)
    {
        lastEvent = e;
        lastEventAt = millis();
        LOG0("Garage door: %s\n", e.c_str());
    }

    uint32_t travelMs() const { return (uint32_t)travelSec * 1000UL; }

    // Called for HomeKit (from update()) and dashboard / serial requests.
    void request(int t, const char *source)
    {
        if (moving && t == moveTarget)
        {
            commandPending = false; // already heading there
            return;
        }
        pendingTarget = t;
        commandPending = true;
        LOG1("%s requested %s%s\n", source, t == Characteristic::TargetDoorState::OPEN ? "OPEN" : "CLOSE",
             moving ? " (queued until the door stops)" : "");
    }

    boolean update() override
    {
        if (target.updated())
            request(target.getNewVal(), "HomeKit");
        return true;
    }

    void startMove(int t, bool byUs, bool alreadyLeft)
    {
        moving = true;
        moveTarget = t;
        commanded = byUs;
        leftStart = alreadyLeft;
        moveStart = millis();
        setObstruction(false);
        int cur = t == Characteristic::TargetDoorState::OPEN ? Characteristic::CurrentDoorState::OPENING
                                                              : Characteristic::CurrentDoorState::CLOSING;
        // Keep a queued request visible as the target in the Home app.
        setStates(cur, commandPending ? pendingTarget : t);
        logEvent(String(t == Characteristic::TargetDoorState::OPEN ? "Opening" : "Closing") +
                 (byUs ? "" : " (remote or wall button)"));
    }

    void arrive(int doorState, const char *why = nullptr)
    {
        moving = false;
        setObstruction(false);
        setStates(doorState, commandPending ? pendingTarget : doorState);
        logEvent(String(stateName(doorState)) + (why ? why : ""));
    }

    // Movement didn't finish as expected. Reported to HomeKit as an obstruction,
    // which is the only alert a garage door opener service has.
    void fail(int doorState, const char *why)
    {
        moving = false;
        commandPending = false; // don't surprise anyone with a later move
        setStates(doorState, doorState == Characteristic::CurrentDoorState::CLOSED ? Characteristic::TargetDoorState::CLOSED
                                                                                   : Characteristic::TargetDoorState::OPEN);
        setObstruction(true);
        logEvent(why);
    }

    void loop() override
    {
        uint32_t now = millis();

        if (relayOn && now - pressAt >= (uint32_t)pulseMs)
            setRelay(false);

        bool closedChanged = closedSw.poll();
        bool openChanged = openSw.poll();
        Position pos = position();
        uint32_t elapsed = now - moveStart;

        if (moving)
        {
            if (moveTarget == Characteristic::TargetDoorState::OPEN)
            {
                if (pos == POS_OPEN)
                    arrive(Characteristic::CurrentDoorState::OPEN);
                else if (pos == POS_CLOSED)
                {
                    if (leftStart && closedChanged) // came back down: reversed or stopped by remote
                        arrive(Characteristic::CurrentDoorState::CLOSED, " (reversed)");
                    else if (!leftStart && elapsed > START_TIMEOUT_MS)
                        fail(Characteristic::CurrentDoorState::CLOSED, "Door didn't respond to open");
                }
                else // between
                {
                    if (!leftStart)
                    {
                        leftStart = true;
                        moveStart = now; // time the travel from when the door actually moves
                    }
                    else if (!openSw.fitted() && elapsed >= travelMs())
                        arrive(Characteristic::CurrentDoorState::OPEN);
                    else if (openSw.fitted() && elapsed > travelMs() * 3 / 2)
                        fail(Characteristic::CurrentDoorState::STOPPED, "Door stopped before fully open");
                }
            }
            else // closing
            {
                if (pos == POS_CLOSED)
                    arrive(Characteristic::CurrentDoorState::CLOSED);
                else if (pos == POS_OPEN)
                {
                    if (leftStart && openChanged) // went back up: safety reversal
                        fail(Characteristic::CurrentDoorState::OPEN, "Door reversed while closing (obstruction?)");
                    else if (!leftStart && elapsed > START_TIMEOUT_MS)
                        fail(Characteristic::CurrentDoorState::OPEN, "Door didn't respond to close");
                }
                else
                {
                    if (!leftStart)
                    {
                        leftStart = true;
                        moveStart = now;
                    }
                    else if (elapsed > travelMs() * 3 / 2)
                    {
                        // Without an open switch, a door that reversed is most likely back up.
                        if (openSw.fitted())
                            fail(Characteristic::CurrentDoorState::STOPPED, "Door stopped before fully closed");
                        else
                            fail(Characteristic::CurrentDoorState::OPEN, "Door didn't close (obstruction?)");
                    }
                }
            }
        }
        else // idle: watch for movement we didn't start
        {
            if (closedChanged)
            {
                if (pos == POS_CLOSED)
                    arrive(Characteristic::CurrentDoorState::CLOSED);
                else
                    startMove(Characteristic::TargetDoorState::OPEN, false, true);
            }
            else if (openChanged)
            {
                if (pos == POS_OPEN)
                    arrive(Characteristic::CurrentDoorState::OPEN);
                else if (pos == POS_BETWEEN)
                    startMove(Characteristic::TargetDoorState::CLOSED, false, true);
            }
        }

        // Carry out a pending request once the door is idle and the relay is free.
        if (commandPending && !moving && !relayOn && now - pressAt >= MIN_PRESS_GAP_MS)
        {
            commandPending = false;
            int t = pendingTarget;
            bool wantOpen = t == Characteristic::TargetDoorState::OPEN;
            bool alreadyThere = wantOpen ? (pos == POS_OPEN || (!openSw.fitted() && pos == POS_BETWEEN &&
                                                                 current.getVal() == Characteristic::CurrentDoorState::OPEN))
                                         : pos == POS_CLOSED;
            if (alreadyThere)
                setStates(wantOpen ? Characteristic::CurrentDoorState::OPEN : Characteristic::CurrentDoorState::CLOSED, t);
            else
            {
                press();
                // Starting from the middle there is no switch to leave.
                startMove(t, true, wantOpen ? pos != POS_CLOSED : pos != POS_OPEN);
            }
        }

        if (reporting && (closedChanged || openChanged))
            Serial.printf("closed switch: %s  open switch: %s  position: %d  state: %s\n",
                          closedSw.active ? "ON" : "off",
                          openSw.fitted() ? (openSw.active ? "ON" : "off") : "n/a", pos, stateName(current.getVal()));
    }
};

//////////////////////////////////
//   SERIAL COMMANDS            //
//////////////////////////////////

void showStatus(const char *)
{
    if (!doorRef)
        return;
    Serial.printf("Door: %s (target %s)%s\n", stateName(doorRef->current.getVal()),
                  doorRef->target.getVal() == 0 ? "open" : "closed",
                  doorRef->obstruction.getVal() ? "  OBSTRUCTION" : "");
    Serial.printf("Closed switch: %s   Open switch: %s\n", doorRef->closedSw.active ? "ON" : "off",
                  doorRef->openSw.fitted() ? (doorRef->openSw.active ? "ON" : "off") : "not fitted");
    Serial.printf("Travel time: %d s   Relay press: %d ms   Presses since boot: %lu\n",
                  doorRef->travelSec, doorRef->pulseMs, (unsigned long)doorRef->pressCount);
    Serial.printf("Last event: %s (%lu s ago)\n", doorRef->lastEvent.c_str(),
                  (unsigned long)((millis() - doorRef->lastEventAt) / 1000));
}

void setReporting(const char *)
{
    reporting = !reporting;
    Serial.printf("Reporting is %s\n", reporting ? "ON" : "OFF");
}

void openCmd(const char *)
{
    String msg;
    deviceCommand(true, msg);
    Serial.printf("%s\n", msg.c_str());
}

void closeCmd(const char *)
{
    String msg;
    deviceCommand(false, msg);
    Serial.printf("%s\n", msg.c_str());
}

//////////////////////////////////
//   DEVICE HOOKS FOR WebPortal  //
//////////////////////////////////

String deviceStatusJson()
{
    if (!doorRef)
        return "\"ready\":false";
    char json[512];
    snprintf(json, sizeof(json),
             "\"ready\":true,\"current\":%d,\"target\":%d,\"obstruction\":%s,\"closedSw\":%s,\"openSw\":%s,"
             "\"moving\":%s,\"moveSec\":%lu,\"pending\":%s,\"travelSec\":%d,\"pulseMs\":%d,\"presses\":%lu,"
             "\"event\":\"%s\",\"eventAgo\":%lu",
             doorRef->current.getVal(), doorRef->target.getVal(),
             doorRef->obstruction.getVal() ? "true" : "false",
             doorRef->closedSw.active ? "true" : "false",
             doorRef->openSw.fitted() ? (doorRef->openSw.active ? "true" : "false") : "null",
             doorRef->moving ? "true" : "false",
             doorRef->moving ? (unsigned long)((millis() - doorRef->moveStart) / 1000) : 0UL,
             doorRef->commandPending ? "true" : "false",
             doorRef->travelSec, doorRef->pulseMs, (unsigned long)doorRef->pressCount,
             doorRef->lastEvent.c_str(), (unsigned long)((millis() - doorRef->lastEventAt) / 1000));
    return json;
}

bool deviceCommand(bool open, String &msg)
{
    if (!doorRef)
    {
        msg = "Device not ready";
        return false;
    }
    int t = open ? Characteristic::TargetDoorState::OPEN : Characteristic::TargetDoorState::CLOSED;
    doorRef->target.setVal(t); // so the Home app shows the new target
    doorRef->request(t, "Dashboard");
    msg = doorRef->moving && doorRef->commandPending
              ? String(open ? "Open" : "Close") + " queued until the door stops"
              : String(open ? "Opening" : "Closing");
    return true;
}

bool deviceSetSettings(int travelSec, int pulseMs, String &msg)
{
    if (!doorRef)
    {
        msg = "Device not ready";
        return false;
    }
    char buf[96];
    if (travelSec < minTravelSec || travelSec > maxTravelSec)
    {
        snprintf(buf, sizeof(buf), "Travel time must be %d-%d seconds", minTravelSec, maxTravelSec);
        msg = buf;
        return false;
    }
    if (pulseMs < minPulseMs || pulseMs > maxPulseMs)
    {
        snprintf(buf, sizeof(buf), "Relay press must be %d-%d ms", minPulseMs, maxPulseMs);
        msg = buf;
        return false;
    }
    doorRef->travelSec = travelSec;
    doorRef->pulseMs = pulseMs;
    doorRef->prefs.putInt(PREFS_TRAVEL, travelSec);
    doorRef->prefs.putInt(PREFS_PULSE, pulseMs);
    snprintf(buf, sizeof(buf), "Saved: travel %d s, relay press %d ms", travelSec, pulseMs);
    msg = buf;
    return true;
}

void deviceSafeStop()
{
    if (doorRef)
        doorRef->setRelay(false);
    else
        digitalWrite(RELAY_PIN, RELAY_ACTIVE_HIGH ? LOW : HIGH);
}

// Factory reset from the dashboard. Same as HomeSpan's 'E' command (erase all
// of NVS and reboot), but the door settings are kept: they belong to the
// installation, not to the network or the HomeKit pairing.
void deviceFactoryReset()
{
    deviceSafeStop();
    bool haveTravel = false, havePulse = false;
    int travel = DEFAULT_TRAVEL_SEC, pulse = DEFAULT_PULSE_MS;
    if (doorRef)
    {
        haveTravel = doorRef->prefs.isKey(PREFS_TRAVEL);
        havePulse = doorRef->prefs.isKey(PREFS_PULSE);
        travel = doorRef->travelSec;
        pulse = doorRef->pulseMs;
        doorRef->prefs.end();
    }

    nvs_flash_erase();
    nvs_flash_init();

    if (haveTravel || havePulse)
    {
        Preferences p;
        p.begin(PREFS_NAMESPACE, false);
        if (haveTravel)
            p.putInt(PREFS_TRAVEL, travel);
        if (havePulse)
            p.putInt(PREFS_PULSE, pulse);
        p.end();
    }
    LOG0("\n*** ALL DATA ERASED except door settings (travel=%d s, press=%d ms). Restarting...\n\n", travel, pulse);
    delay(100);
    ESP.restart();
}

//////////////////////////////////

// The status LED, with a way to take it over from HomeSpan. HomeSpan flashes it
// rapidly once "Launch Access Point" is selected and only its built-in setup
// portal changes that, so ours has to show for itself that it is ready.
struct StatusLight : Blinkable
{
    Pixel pixel{STATUS_PIXEL_PIN};
    volatile bool portalReady = false;

    void on() override
    {
        if (!portalReady)
            pixel.set(Pixel::HSV(0, 100, 100)); // red, HomeSpan's default
    }
    void off() override
    {
        if (!portalReady)
            pixel.off();
    }
    int getPin() override { return pixel.getPin(); }
};
static StatusLight *statusLight = nullptr;

void deviceShowPortalReady()
{
    statusLight->portalReady = true;
    delay(20); // let a blink that is already under way finish
    statusLight->pixel.set(Pixel::HSV(240, 100, 100));
}

void setup()
{
    // Release the relay as early as possible after reset.
    pinMode(RELAY_PIN, OUTPUT);
    digitalWrite(RELAY_PIN, RELAY_ACTIVE_HIGH ? LOW : HIGH);

    Serial.begin(115200);
    statusLight = new StatusLight();
    homeSpan.setStatusDevice(statusLight); // on-board RGB LED
    homeSpan.setControlPin(CONTROL_PIN);
#ifdef OTA_PASSWORD
    homeSpan.enableOTA(OTA_PASSWORD); // from secrets.h; survives factory reset
#else
    homeSpan.enableOTA(); // password stored in NVS (serial 'O' command)
#endif
    webPortalInit(); // captive-portal Wi-Fi setup + dashboard on DASHBOARD_PORT
    // Hostname "garage-<mac>.local", from the chip's factory MAC (eFuse),
    // so it never changes, even after a factory reset gives HomeKit a new ID.
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    static char hostSuffix[16];
    snprintf(hostSuffix, sizeof(hostSuffix), "-%02x%02x%02x%02x%02x%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    homeSpan.setHostNameSuffix(hostSuffix);
    homeSpan.begin(Category::GarageDoorOpeners, "HomeSpan Garage Door", HOSTNAME_BASE);

    new SpanAccessory();
    new Service::AccessoryInformation();
    new Characteristic::Identify();
    new Characteristic::FirmwareRevision(FW_VERSION);

    doorRef = new DEV_GarageDoor();
    new SpanUserCommand('s', "Show door status", showStatus);
    new SpanUserCommand('r', "Toggle reporting", setReporting);
    new SpanUserCommand('o', "Open the door", openCmd);
    new SpanUserCommand('c', "Close the door", closeCmd);
}

//////////////////////////////////////

void loop()
{
    homeSpan.poll();
    webPortalLoop();
}
